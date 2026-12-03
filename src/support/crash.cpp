#include "reemotion/support/crash.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

namespace reemotion::support {
namespace {
constexpr int signals[]{SIGSEGV, SIGBUS, SIGILL,  SIGFPE,  SIGABRT,
                        SIGTRAP, SIGSYS, SIGQUIT, SIGXCPU, SIGXFSZ};
constexpr std::size_t alt_bytes = 128 * 1024;
static_assert(std::atomic<int>::is_always_lock_free);
static_assert(std::atomic<CrashMemory *>::is_always_lock_free);
static_assert(std::atomic<const void *>::is_always_lock_free);
std::mutex install_mutex; // Never touched by the signal path.
std::atomic<int> report_fd{-1};
std::atomic_flag dumping = ATOMIC_FLAG_INIT;
thread_local std::atomic<CrashMemory *> memory_slots[8]{};

Error error(const char *message, int code = errno) {
  return {std::error_code(code, std::generic_category()), message};
}

struct AlternateStack {
  void *mapping = MAP_FAILED;
  std::size_t mapping_bytes{};
  stack_t previous{};
  bool initialized{};
  ~AlternateStack() {
    if (mapping != MAP_FAILED) {
      // Restoration must succeed before unmapping memory the kernel may use.
      if (::sigaltstack(&previous, nullptr) == 0)
        ::munmap(mapping, mapping_bytes);
    }
  }
};

// All helpers below this point are allocation-/lock-/stdio-/unwinder-free.
// Linux syscall() is a thin syscall/errno adapter; do not use cancellable libc
// read/write wrappers or introduce symbolization/dynamic-loader calls here.
bool write_all(int fd, const char *data, std::size_t bytes) noexcept {
  unsigned interruptions = 0;
  while (bytes) {
    const auto n = ::syscall(SYS_write, fd, data, bytes);
    if (n > 0) {
      data += n;
      bytes -= static_cast<std::size_t>(n);
    } else if (n < 0 && errno == EINTR && ++interruptions < 8) {
      continue;
    } else {
      return false;
    }
  }
  return true;
}

struct Output {
  int fd;
  char buffer[1024];
  std::size_t used{};
  bool good = true;
  explicit Output(int descriptor) noexcept : fd(descriptor) {}
  void flush() noexcept {
    if (good && used)
      good = write_all(fd, buffer, used);
    used = 0;
  }
  void character(char c) noexcept {
    if (used == sizeof(buffer))
      flush();
    buffer[used++] = c;
  }
  void text(const char *s) noexcept {
    while (*s)
      character(*s++);
  }
  void hex(std::uint64_t value) noexcept {
    text("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
      character("0123456789abcdef"[(value >> shift) & 15]);
  }
  void field(const char *name, std::uint64_t value) noexcept {
    text(name);
    character('=');
    hex(value);
    character('\n');
  }
};

long safe_read(std::uintptr_t address, void *destination,
               std::size_t bytes) noexcept {
  iovec local{destination, bytes};
  iovec remote{reinterpret_cast<void *>(address), bytes};
  // syscall's variadic stack arguments are machine words, including flags.
  return ::syscall(SYS_process_vm_readv, ::syscall(SYS_getpid), &local, 1UL,
                   &remote, 1UL, 0UL);
}

void memory(Output &out, const char *name, std::uintptr_t address,
            std::size_t bytes) noexcept {
  out.text(name);
  out.character('\n');
  out.field("address", address);
  // Read one small range at a time; handle EFAULT/EPERM/short reads without
  // direct loads from suspect memory or recursive faults.
  unsigned char data[32];
  std::size_t copied = 0;
  while (copied < bytes && address <= UINTPTR_MAX - copied) {
    const auto count = std::min(sizeof(data), bytes - copied);
    const auto n = safe_read(address + copied, data, count);
    if (n <= 0) {
      out.text("unreadable errno=");
      out.hex(static_cast<unsigned>(errno));
      out.character('\n');
      return;
    }
    out.hex(address + copied);
    out.character(':');
    for (long i = 0; i < n; ++i) {
      out.character(' ');
      out.character("0123456789abcdef"[data[i] >> 4]);
      out.character("0123456789abcdef"[data[i] & 15]);
    }
    out.character('\n');
    copied += static_cast<std::size_t>(n);
  }
}

void proc_file(Output &out, const char *path, std::size_t limit) noexcept {
  out.text(path);
  out.character('\n');
  out.flush();
  const auto fd = ::syscall(SYS_openat, AT_FDCWD, path,
                            O_RDONLY | O_CLOEXEC | O_NONBLOCK, 0);
  if (fd < 0) {
    out.field("unavailable errno", static_cast<unsigned>(errno));
    return;
  }
  char data[1024];
  while (limit && out.good) {
    const auto n = ::syscall(SYS_read, fd, data, std::min(sizeof(data), limit));
    if (n <= 0)
      break;
    out.good = write_all(out.fd, data, static_cast<std::size_t>(n));
    limit -= static_cast<std::size_t>(n);
  }
  ::syscall(SYS_close, fd);
  out.text(limit ? "\n" : "\n[truncated]\n");
}

// Queue to this same thread while the original signal is still blocked. On
// sigreturn the kernel restores the interrupted registers/mask, then performs
// the default core action. Preserve original siginfo where Linux permits it.
void terminate(int signal, siginfo_t *info) noexcept {
  struct sigaction action{};
  action.sa_handler = SIG_DFL;
  ::sigemptyset(&action.sa_mask);
  if (::sigaction(signal, &action, nullptr) != 0)
    ::_exit(128 + signal);
  const auto pid = ::syscall(SYS_getpid);
  const auto tid = ::syscall(SYS_gettid);
  if (info && ::syscall(SYS_rt_tgsigqueueinfo, pid, tid, signal, info) == 0)
    return;
  if (::syscall(SYS_tgkill, pid, tid, signal) != 0)
    ::_exit(128 + signal);
}

void handler(int signal, siginfo_t *info, void *raw) noexcept;
} // namespace

struct CrashMemoryAccess {
  static void dump(Output &out) noexcept {
    for (auto &slot : memory_slots)
      if (auto *region = slot.load(std::memory_order_acquire))
        memory(out, region->label_,
               reinterpret_cast<std::uintptr_t>(
                   region->address_.load(std::memory_order_relaxed)),
               std::min(region->bytes_, std::size_t{4096}));
  }
};

namespace {
void handler(int signal, siginfo_t *info, void *raw) noexcept {
  if (dumping.test_and_set(std::memory_order_relaxed)) {
    terminate(signal, info); // Concurrent/nested faults cannot wait on a lock.
    return;
  }
  // A file-size limit must not replace the original crash with SIGXFSZ when
  // writing the report. This process is already on its fatal termination path.
  if (signal != SIGXFSZ) {
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    ::sigemptyset(&ignore.sa_mask);
    (void)::sigaction(SIGXFSZ, &ignore, nullptr);
  }
  Output out{report_fd.load(std::memory_order_relaxed)};
  out.text("\nREEMOTION CRASH v1\n");
  out.field("signal", signal);
  out.field("si_code", info ? static_cast<std::int64_t>(info->si_code) : 0);
  if (info &&
      (signal == SIGSEGV || signal == SIGBUS || signal == SIGILL ||
       signal == SIGFPE || signal == SIGTRAP) &&
      info->si_code > 0)
    out.field("fault_address", reinterpret_cast<std::uintptr_t>(info->si_addr));
  out.field("pid", ::syscall(SYS_getpid));
  out.field("tid", ::syscall(SYS_gettid));
  timespec timestamp{};
  if (::syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &timestamp) == 0) {
    out.field("monotonic_seconds", timestamp.tv_sec);
    out.field("monotonic_nanoseconds", timestamp.tv_nsec);
  }
  const char on_stack{};
  out.field("handler_stack", reinterpret_cast<std::uintptr_t>(&on_stack));
  std::uintptr_t pc = 0, sp = 0, fp = 0;
  auto *context = static_cast<ucontext_t *>(raw);
  if (info)
    memory(out, "siginfo", reinterpret_cast<std::uintptr_t>(info),
           sizeof(*info));
  if (context) {
    memory(out, "interrupted_signal_mask",
           reinterpret_cast<std::uintptr_t>(&context->uc_sigmask),
           sizeof(context->uc_sigmask));
#if defined(__x86_64__)
    out.text("architecture=x86_64\n");
    constexpr const char *names[]{
        "r8",  "r9",     "r10",    "r11", "r12",    "r13",     "r14", "r15",
        "rdi", "rsi",    "rbp",    "rbx", "rdx",    "rax",     "rcx", "rsp",
        "rip", "eflags", "csgsfs", "err", "trapno", "oldmask", "cr2"};
    static_assert(std::size(names) == NGREG);
    for (unsigned i = 0; i < NGREG; ++i)
      out.field(names[i], context->uc_mcontext.gregs[i]);
    pc = context->uc_mcontext.gregs[REG_RIP];
    sp = context->uc_mcontext.gregs[REG_RSP];
    fp = context->uc_mcontext.gregs[REG_RBP];
    memory(out, "host_fp_state",
           reinterpret_cast<std::uintptr_t>(context->uc_mcontext.fpregs),
           sizeof(*context->uc_mcontext.fpregs));
#elif defined(__aarch64__)
    out.text("architecture=aarch64\n");
    for (unsigned i = 0; i < 31; ++i) {
      out.text("x");
      out.hex(i);
      out.character('=');
      out.hex(context->uc_mcontext.regs[i]);
      out.character('\n');
    }
    out.field("pstate", context->uc_mcontext.pstate);
    out.field("fault_address_register", context->uc_mcontext.fault_address);
    pc = context->uc_mcontext.pc;
    sp = context->uc_mcontext.sp;
    fp = context->uc_mcontext.regs[29];
    memory(out, "host_extension_state",
           reinterpret_cast<std::uintptr_t>(context->uc_mcontext.__reserved),
           sizeof(context->uc_mcontext.__reserved));
#endif
  }
  out.field("pc", pc);
  out.field("sp", sp);
  out.field("fp", fp);
  out.text(
      "frame_chain (best effort; optimized/tail/fiber frames may be absent)\n");
  out.field("#0", pc);
  for (unsigned i = 0; fp && i < 63; ++i) {
    if (fp < sp || fp - sp > 8 * 1024 * 1024 || fp % sizeof(std::uintptr_t))
      break;
    std::uintptr_t frame[2];
    if (safe_read(fp, frame, sizeof(frame)) != sizeof(frame) || !frame[1])
      break;
    out.field("return_pc", frame[1]);
    if (frame[0] <= fp)
      break;
    fp = frame[0];
  }
  memory(out, "host_stack", sp, 4096);
  memory(out, "host_code", pc, 128);
  CrashMemoryAccess::dump(out);
  proc_file(out, "/proc/thread-self/comm", 128);
  proc_file(out, "/proc/thread-self/status", 16384);
  proc_file(out, "/proc/self/status", 16384);
  proc_file(out, "/proc/self/limits", 8192);
  proc_file(out, "/proc/self/maps", 256 * 1024);
  out.text("END REEMOTION CRASH\n");
  out.flush();
  terminate(signal, info);
}
} // namespace

Result<void> initialize_crash_thread() {
  thread_local AlternateStack stack;
  if (stack.initialized)
    return {};
  if (::sigaltstack(nullptr, &stack.previous) != 0)
    return failure(error("Cannot inspect alternate signal stack"));
  if (!(stack.previous.ss_flags & SS_DISABLE)) {
    stack.initialized = true;
    return {};
  }
  const auto page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0)
    return failure(error("Cannot determine signal-stack page size", EINVAL));
  const auto bytes = (alt_bytes + page - 1) / page * page;
  const auto total = bytes + 2 * page;
  auto *mapping =
      ::mmap(nullptr, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED)
    return failure(error("Cannot allocate alternate signal stack"));
  auto *data = static_cast<char *>(mapping) + page;
  if (::mprotect(data, bytes, PROT_READ | PROT_WRITE) != 0) {
    const auto saved = errno;
    ::munmap(mapping, total);
    return failure(error("Cannot enable alternate signal stack", saved));
  }
  stack_t next{data, 0, bytes};
  if (::sigaltstack(&next, nullptr) != 0) {
    const auto saved = errno;
    ::munmap(mapping, total);
    return failure(error("Cannot bind alternate signal stack", saved));
  }
  stack.mapping = mapping;
  stack.mapping_bytes = total;
  stack.initialized = true;
  return {};
}

struct CrashDiagnostics::Impl {
  int fd = -1;
  struct sigaction previous[std::size(signals)]{};
  unsigned installed{};
};

CrashDiagnostics::CrashDiagnostics(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

Result<std::unique_ptr<CrashDiagnostics>>
CrashDiagnostics::create(const std::filesystem::path &report) {
  std::lock_guard lock(install_mutex);
  if (report_fd.load() != -1)
    return failure(error("Crash diagnostics already installed", EBUSY));
  auto thread = initialize_crash_thread();
  if (!thread)
    return failure(std::move(thread).take_error());
  auto impl = std::make_unique<Impl>();
  impl->fd = ::open(
      report.c_str(),
      O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
  if (impl->fd < 0)
    return failure(error("Cannot create crash report"));
  struct stat status{};
  if (::fstat(impl->fd, &status) != 0 || !S_ISREG(status.st_mode)) {
    ::close(impl->fd);
    return failure(error("Crash report must be a regular file", EINVAL));
  }
  Output preamble{impl->fd};
  preamble.text(
      "ReEmotion crash diagnostics v1; native core policy unchanged\n");
  char executable[4096];
  const auto n = ::readlink("/proc/self/exe", executable, sizeof(executable));
  if (n > 0) {
    preamble.text("executable=");
    for (ssize_t i = 0; i < n; ++i)
      preamble.character(executable[i]);
    preamble.character('\n');
  }
  proc_file(preamble, "/proc/sys/kernel/core_pattern", 4096);
  preamble.flush();
  if (!preamble.good) {
    ::close(impl->fd);
    return failure(error("Cannot initialize crash report", EIO));
  }
  // Resolve the syscall adapter during normal startup, before any signal path.
  (void)::syscall(SYS_getpid);
  dumping.clear();
  report_fd.store(impl->fd, std::memory_order_release);
  struct sigaction action{};
  action.sa_sigaction = handler;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  ::sigemptyset(&action.sa_mask);
  for (int signal : signals)
    ::sigaddset(&action.sa_mask, signal);
  for (int signal : signals) {
    if (::sigaction(signal, &action, &impl->previous[impl->installed]) != 0) {
      const auto saved = errno;
      while (impl->installed) {
        --impl->installed;
        ::sigaction(signals[impl->installed], &impl->previous[impl->installed],
                    nullptr);
      }
      report_fd.store(-1);
      ::close(impl->fd);
      return failure(error("Cannot install fatal signal diagnostics", saved));
    }
    ++impl->installed;
  }
  return std::unique_ptr<CrashDiagnostics>(
      new CrashDiagnostics(std::move(impl)));
}

CrashDiagnostics::~CrashDiagnostics() {
  std::lock_guard lock(install_mutex);
  for (unsigned i = 0; i < impl_->installed; ++i)
    ::sigaction(signals[i], &impl_->previous[i], nullptr);
  report_fd.store(-1);
  ::close(impl_->fd);
}

CrashMemory::CrashMemory(const char *label, const void *address,
                         std::size_t bytes) noexcept
    : address_(address), bytes_(bytes) {
  for (unsigned i = 0; label && i + 1 < sizeof(label_) && label[i]; ++i)
    label_[i] = label[i];
  for (unsigned i = 0; i < std::size(memory_slots); ++i)
    if (!memory_slots[i].load(std::memory_order_relaxed)) {
      slot_ = i;
      memory_slots[i].store(this, std::memory_order_release);
      break;
    }
}
CrashMemory::~CrashMemory() {
  if (slot_ < std::size(memory_slots))
    memory_slots[slot_].store(nullptr, std::memory_order_release);
}
void CrashMemory::set_address(const void *address) noexcept {
  address_.store(address, std::memory_order_relaxed);
}
} // namespace reemotion::support
