#include "reemotion/support/crash.hpp"
#include "reemotion/support/logger.hpp"
#include <array>
#include <csignal>
#include <cstdlib>
#include <doctest/doctest.h>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace reemotion::support;
struct Directory {
  std::filesystem::path path;
  Directory() {
    char pattern[] = "/tmp/reemotion-crash-test-XXXXXX";
    if (const auto p = ::mkdtemp(pattern))
      path = p;
  }
  ~Directory() {
    std::error_code ignored;
    if (!path.empty())
      std::filesystem::remove_all(path, ignored);
  }
};
std::string contents(const std::filesystem::path &path) {
  std::ifstream input(path);
  return {std::istreambuf_iterator<char>(input), {}};
}
std::uint64_t field(const std::string &report, const char *key) {
  const auto position = report.find(std::string(key) + "=0x");
  if (position == std::string::npos)
    return 0;
  std::istringstream text(
      report.substr(position + std::char_traits<char>::length(key) + 3));
  std::uint64_t result{};
  text >> std::hex >> result;
  return result;
}
struct Probe {
  std::uintptr_t stack_begin{}, stack_end{};
  bool initialized{};
};
__attribute__((noinline)) void overflow(unsigned depth) {
  volatile unsigned char storage[4096];
  storage[depth % sizeof(storage)] = static_cast<unsigned char>(depth);
  if (depth != ~0u)
    overflow(depth + 1);
  asm volatile("" : : "r"(&storage) : "memory");
}
void trigger(int signal, bool exhaust) {
  if (exhaust)
    overflow(0);
  if (signal == SIGSEGV) {
    auto *page =
        ::mmap(nullptr, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED)
      ::_exit(75);
    *static_cast<volatile unsigned char *>(page) = 1;
  }
  ::raise(signal);
  ::_exit(76);
}
struct ChildReport {
  int status{};
  Probe probe;
  std::string text;
};
ChildReport crash(const std::filesystem::path &path, int signal,
                  bool worker = false, bool exhaust = false,
                  bool output_failure = false) {
  int channel[2];
  REQUIRE(::pipe(channel) == 0);
  const auto child = ::fork();
  REQUIRE(child >= 0);
  if (!child) {
    ::close(channel[0]);
    const rlimit no_core{0, 0};
    ::setrlimit(RLIMIT_CORE, &no_core); // Tests never leave large native cores.
    ::alarm(10);
    auto diagnostics = CrashDiagnostics::create(path);
    if (!diagnostics)
      ::_exit(73);
    if (output_failure) {
      const rlimit no_output{0, 0};
      ::setrlimit(RLIMIT_FSIZE, &no_output);
    }
    auto body = [&] {
      const auto initialized = initialize_crash_thread();
      stack_t stack{};
      ::sigaltstack(nullptr, &stack);
      const auto begin = reinterpret_cast<std::uintptr_t>(stack.ss_sp);
      Probe probe{begin, begin + stack.ss_size, bool(initialized)};
      (void)::write(channel[1], &probe, sizeof(probe));
      const std::array<unsigned char, 4> bytes{0xab, 0xcd, 0x12, 0x34};
      std::optional<CrashMemory> earlier;
      earlier.emplace("removed non-LIFO region", bytes.data(), bytes.size());
      CrashMemory memory("test published bytes", nullptr, bytes.size());
      memory.set_address(bytes.data());
      CrashMemory bad("test unreadable", reinterpret_cast<void *>(1), 32);
      earlier.reset(); // Coroutine tasks need not complete in nesting order.
      {
        CrashMemory removed("removed region", bytes.data(), bytes.size());
      }
      trigger(signal, exhaust);
    };
    if (worker) {
      std::thread thread(body);
      thread.join();
    } else {
      body();
    }
    ::_exit(74);
  }
  ::close(channel[1]);
  ChildReport result;
  REQUIRE(::waitpid(child, &result.status, 0) == child);
  const auto n = ::read(channel[0], &result.probe, sizeof(result.probe));
  ::close(channel[0]);
  CHECK(n == sizeof(result.probe));
  result.text = contents(path);
  return result;
}
} // namespace

TEST_CASE("Crash diagnostics preserve every fatal signal and bounded context") {
  Directory directory;
  REQUIRE_FALSE(directory.path.empty());
  for (const auto signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP,
                            SIGSYS, SIGQUIT, SIGXCPU, SIGXFSZ}) {
    CAPTURE(signal);
    auto result = crash(directory.path / std::to_string(signal), signal);
    REQUIRE(WIFSIGNALED(result.status));
    CHECK(WTERMSIG(result.status) == signal);
    CHECK(result.probe.initialized);
    CHECK(field(result.text, "signal") == static_cast<unsigned>(signal));
    CHECK(field(result.text, "pc") != 0);
    CHECK(field(result.text, "sp") != 0);
    const auto handler = field(result.text, "handler_stack");
    CHECK(handler >= result.probe.stack_begin);
    CHECK(handler < result.probe.stack_end);
    const auto region = result.text.find("test published bytes");
    INFO(result.text.substr(region == std::string::npos ? 0 : region, 220));
    CHECK(result.text.find("ab cd 12 34") != std::string::npos);
    CHECK(result.text.find(
              "test unreadable\naddress=0x0000000000000001\nunreadable") !=
          std::string::npos);
    CHECK(result.text.find("removed region") == std::string::npos);
    CHECK(result.text.find("removed non-LIFO region") == std::string::npos);
    CHECK(result.text.find("/proc/self/maps\n") != std::string::npos);
    CHECK(result.text.find("/proc/self/limits\n") != std::string::npos);
    CHECK(result.text.ends_with("END REEMOTION CRASH\n"));
    CHECK(result.text.size() < 512 * 1024);
  }
}

TEST_CASE("Crash diagnostics handle worker faults and real stack exhaustion") {
  Directory directory;
  REQUIRE_FALSE(directory.path.empty());
  for (const bool exhaust : {false, true}) {
    CAPTURE(exhaust);
    auto result = crash(directory.path / (exhaust ? "overflow" : "worker"),
                        SIGSEGV, true, exhaust);
    REQUIRE(WIFSIGNALED(result.status));
    CHECK(WTERMSIG(result.status) == SIGSEGV);
    CHECK(result.probe.initialized);
    const auto handler = field(result.text, "handler_stack");
    CHECK(handler >= result.probe.stack_begin);
    CHECK(handler < result.probe.stack_end);
    CHECK(result.text.find("END REEMOTION CRASH\n") != std::string::npos);
  }
}

TEST_CASE("Crash report write failure preserves the original fatal signal") {
  Directory directory;
  REQUIRE_FALSE(directory.path.empty());
  auto result =
      crash(directory.path / "failed-output", SIGSYS, false, false, true);
  REQUIRE(WIFSIGNALED(result.status));
  CHECK(WTERMSIG(result.status) == SIGSYS);
  CHECK(result.text.find("ReEmotion crash diagnostics v1") == 0);
  CHECK(result.text.find("END REEMOTION CRASH") == std::string::npos);
}

TEST_CASE(
    "Crash diagnostics reject duplicate owners and restore dispositions") {
  Directory directory;
  REQUIRE_FALSE(directory.path.empty());
  struct sigaction before{}, during{}, after{};
  REQUIRE(::sigaction(SIGABRT, nullptr, &before) == 0);
  {
    auto diagnostics = CrashDiagnostics::create(directory.path / "first");
    REQUIRE(diagnostics);
    CHECK_FALSE(CrashDiagnostics::create(directory.path / "duplicate"));
    REQUIRE(::sigaction(SIGABRT, nullptr, &during) == 0);
    CHECK(during.sa_sigaction != before.sa_sigaction);
    CHECK((during.sa_flags & SA_ONSTACK) != 0);
  }
  REQUIRE(::sigaction(SIGABRT, nullptr, &after) == 0);
  CHECK(after.sa_sigaction == before.sa_sigaction);
  CHECK_FALSE(CrashDiagnostics::create(directory.path / "first"));
  std::filesystem::create_symlink(directory.path / "target",
                                  directory.path / "link");
  CHECK_FALSE(CrashDiagnostics::create(directory.path / "link"));
  CHECK_FALSE(std::filesystem::exists(directory.path / "target"));
  CHECK(CrashDiagnostics::create(directory.path / "second"));
}

TEST_CASE("Logger sessions prepare crash reports even with normal logs off") {
  Directory directory;
  REQUIRE_FALSE(directory.path.empty());
  LoggerOptions options;
  options.directory = directory.path;
  options.level = LogLevel::off;
  auto logger = LoggerManager::create(options);
  REQUIRE(logger);
  const auto path = (*logger)->session_path() / "crash.txt";
  CHECK(contents(path).find("ReEmotion crash diagnostics v1") == 0);
  (*logger)->shutdown();
  CHECK(CrashDiagnostics::create(directory.path / "after-shutdown"));
}

TEST_CASE(
    "Crash thread initialization is idempotent and respects borrowed stacks") {
  bool initialized = false, unchanged = false;
  auto *memory = ::mmap(nullptr, 128 * 1024, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  REQUIRE(memory != MAP_FAILED);
  std::thread borrowed([&] {
    stack_t stack{memory, 0, 128 * 1024};
    if (::sigaltstack(&stack, nullptr) != 0)
      return;
    initialized =
        bool(initialize_crash_thread()) && bool(initialize_crash_thread());
    stack_t after{};
    unchanged = ::sigaltstack(nullptr, &after) == 0 && after.ss_sp == memory &&
                after.ss_size == stack.ss_size;
  });
  borrowed.join();
  CHECK(initialized);
  CHECK(unchanged);
  CHECK(::munmap(memory, 128 * 1024) == 0);
  initialized = unchanged = false;
  std::thread owned([&] {
    initialized = bool(initialize_crash_thread());
    stack_t first{}, second{};
    ::sigaltstack(nullptr, &first);
    initialized &= bool(initialize_crash_thread());
    ::sigaltstack(nullptr, &second);
    unchanged = first.ss_sp && first.ss_sp == second.ss_sp &&
                first.ss_size == second.ss_size &&
                !(second.ss_flags & SS_DISABLE);
  });
  owned.join();
  CHECK(initialized);
  CHECK(unchanged);
}
