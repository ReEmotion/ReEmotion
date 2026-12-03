#include "reemotion/runtime/ee_threads.hpp"
#include "../aot/stub/static_mapping.h"
#include "ee_dmac.hpp"
#include "ee_intc.hpp"
#include "ee_kernel_cycles.hpp"
#include "ee_kernel_helpers.hpp"
#include "reemotion/runtime/ee_arguments.hpp"
#include "reemotion/runtime/ee_quota.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include "serial_state.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <etl/deque.h>
#include <optional>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#if __has_feature(thread_sanitizer)
#include <sanitizer/tsan_interface.h>
#endif
#if __has_feature(address_sanitizer)
#include <sanitizer/common_interface_defs.h>
#endif

namespace reemotion::runtime {
namespace {
// Host call-boundary state only; guest banks live in the independent EE record.
struct alignas(16) Fiber {
  std::uint64_t rsp{}, rip{}, rbx{}, rbp{}, r12{}, r13{}, r14{}, r15{};
  std::uint32_t mxcsr{};
  std::uint16_t control{}, reserved{};
  void *sanitizer{};
#if __has_feature(address_sanitizer)
  const void *stack_bottom{};
  std::size_t stack_size{};
  Fiber *previous{};
#endif
};
static_assert(offsetof(Fiber, rsp) == 0 && offsetof(Fiber, rip) == 8 &&
              offsetof(Fiber, rbx) == 16 && offsetof(Fiber, rbp) == 24 &&
              offsetof(Fiber, r12) == 32 && offsetof(Fiber, r13) == 40 &&
              offsetof(Fiber, r14) == 48 && offsetof(Fiber, r15) == 56 &&
              offsetof(Fiber, mxcsr) == 64 && offsetof(Fiber, control) == 68);
#if __has_feature(address_sanitizer)
static_assert(sizeof(Fiber) == 112);
#else
static_assert(sizeof(Fiber) == 80);
#endif
#if defined(__x86_64__)
extern "C" void reemotion_ee_fiber_switch(Fiber *, const Fiber *);
extern "C" void reemotion_ee_fiber_bootstrap();
#else
static void reemotion_ee_fiber_switch(Fiber *, const Fiber *) { std::abort(); }
static void reemotion_ee_fiber_bootstrap() { std::abort(); }
#endif
#if __has_feature(address_sanitizer)
__attribute__((no_sanitize("address"))) static void
finish_fiber(Fiber *current) {
  __sanitizer_finish_switch_fiber(current->sanitizer,
                                  &current->previous->stack_bottom,
                                  &current->previous->stack_size);
}
#endif
// The assembly switch cannot maintain sanitizer stack state. Uninstrumented
// wrappers keep each suspended caller's logical/fake frame on its own stack.
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
__attribute__((no_sanitize("thread", "address")))
#endif
static void switch_fiber(Fiber *from, Fiber *to, bool final = false) {
#if __has_feature(thread_sanitizer)
  __tsan_switch_to_fiber(to->sanitizer, 0);
#endif
#if __has_feature(address_sanitizer)
  to->previous = from;
  if (final)
    from->sanitizer = nullptr;
  __sanitizer_start_switch_fiber(final ? nullptr : &from->sanitizer,
                                 to->stack_bottom, to->stack_size);
#else
  (void) final;
#endif
  reemotion_ee_fiber_switch(from, to);
#if __has_feature(address_sanitizer)
  finish_fiber(from);
#endif
}
struct Stack {
  Stack() = default;
  Stack(const Stack &) = delete;
  Stack &operator=(const Stack &) = delete;
  Stack(Stack &&) = delete;
  Stack &operator=(Stack &&) = delete;
  void *mapping = MAP_FAILED;
  std::size_t size{};
#if __has_feature(thread_sanitizer)
  void *sanitizer{};
#endif
  ~Stack() {
#if __has_feature(thread_sanitizer)
    // Stacks are released on the dispatcher/owner only after suspension.
    if (sanitizer)
      __tsan_destroy_fiber(sanitizer);
#endif
    if (mapping != MAP_FAILED)
      munmap(mapping, size);
  }
  bool allocate(std::size_t bytes, Fiber &f, void (*body)(void *), void *arg) {
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0)
      return false;
    size = bytes + 2 * page;
    mapping =
        mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED || mprotect(static_cast<char *>(mapping) + page,
                                          bytes, PROT_READ | PROT_WRITE))
      return false;
    f = {};
#if __has_feature(address_sanitizer)
    f.stack_bottom = static_cast<char *>(mapping) + page;
    f.stack_size = bytes;
#endif
#if __has_feature(thread_sanitizer)
    sanitizer = __tsan_create_fiber(0);
    f.sanitizer = sanitizer;
#endif
    f.rsp = reinterpret_cast<std::uintptr_t>(mapping) + page + bytes;
    f.rip = reinterpret_cast<std::uintptr_t>(&reemotion_ee_fiber_bootstrap);
    f.r12 = reinterpret_cast<std::uintptr_t>(arg);
    f.r13 = reinterpret_cast<std::uintptr_t>(body);
#if defined(__x86_64__)
    asm volatile("stmxcsr %0" : "=m"(f.mxcsr));
    asm volatile("fnstcw %0" : "=m"(f.control));
#endif
    return true;
  }
};
} // namespace
struct EeThreads::Impl {
  // A whole-module unoptimized EE function can spill beyond 1 MiB. mmap
  // reserves this guarded host stack lazily; it is independent of guest SP.
  static constexpr std::size_t host_stack_bytes = 8U << 20;
  // Ready includes the running head. Finishing cannot restart until its guest
  // and provider frames have returned to the dispatcher.
  enum class State { dormant, ready, sleeping, semaphore, finishing };
  struct Thread {
    Thread() {}
    Impl *owner{};
    unsigned id{}, priority{}, initial_priority{}, prev{}, next{};
    State state = State::dormant;
    ReEmotionEeContextV1 context{};
    ReEmotionEeContextV1 *cpu{};
    Fiber fiber{};
    std::optional<Stack> stack;
    std::uint32_t function{}, guest_stack{}, stack_size{}, gp{}, wakeups{},
        wait_sema{}, heap_end{}, attributes{}, option{};
    std::int32_t wait_result{};
    // Suspension does not remove a sleep/semaphore wait; completion may clear
    // that wait while this flag still prevents ready-queue membership.
    bool started{}, kernel_exit{}, delete_on_exit{}, cancelled{}, suspended{};
  };
  static constexpr std::size_t thread_capacity = 256;
  struct Sema {
    Sema() {}
    unsigned count{}, maximum{}, initial{}, attributes{}, option{};
    // A guest thread can belong to at most one semaphore wait queue.
    etl::deque<unsigned, thread_capacity> waiters;
  };
  ReEmotionMachineV1 &machine;
  ReEmotionEeContextV1 &root;
  const GuestImage &image;
  Execute execute;
  void *opaque;
  bool registered{}, stopping{}, ran{}, interrupt_active{}, idle_interrupt{};
  bool cooperative{}, in_guest{}, finished{};
  std::optional<EeRuntimeWait> runtime_wait;
  std::uint32_t callback_return = EeThreads::interrupt_return_pc;
  EeThreadStats statistics;
  detail::EeKernelHelpers helpers;
  detail::EeIntcHandlers intc;
  detail::EeDmacHandlers dmac;
  unsigned current{}, previous{}, root_return{}, reap_owner{};
  // Construct records in their final slots: retained fibers borrow Thread/CPU
  // addresses until their provider frames return and the dispatcher reaps them.
  std::array<std::optional<Thread>, thread_capacity + 1> threads;
  std::array<std::optional<Sema>, 257> semas;
  std::array<unsigned, 128> head{}, tail{};
  std::array<std::uint64_t, 2> bitmap{};
  Fiber owner{}, dispatch{};
  Stack dispatcher_stack;
  EeLaunchArguments arguments;
  // Session-local OSD2 settings: English, 4:3, RGB and UTC. Keep this raw
  // guest word, including its writable version bits used by InitExecPS2.
  std::uint32_t osd_config = 0x00012010;
  // Kernel-owned software registers are not physical SIF flags. A guest write
  // records local SDK state only; it cannot boot an absent IOP or finish RPC.
  std::array<std::uint32_t, 3> sif_system{};
  std::string error;
  Impl(ReEmotionMachineV1 &m, ReEmotionEeContextV1 &r, const GuestImage &g,
       Execute e, void *o, EeLaunchArguments a)
      : machine(m), root(r), image(g), execute(e), opaque(o),
        helpers(*m.memory, g, m.hle->devices, &m, &statistics.kernel_cost_fp8),
        arguments(std::move(a)) {}
  Thread &active() { return *threads[current]; }
  bool halted() const {
    return stopping || (current && threads[current]->cancelled);
  }
  void enqueue(Thread &t) {
    t.state = State::ready;
    if (t.suspended)
      return;
    t.prev = tail[t.priority];
    t.next = 0;
    if (t.prev)
      threads[t.prev]->next = t.id;
    else
      head[t.priority] = t.id;
    tail[t.priority] = t.id;
    bitmap[t.priority / 64] |= 1ULL << (t.priority % 64);
  }
  void unlink(Thread &t) {
    if (t.prev)
      threads[t.prev]->next = t.next;
    else
      head[t.priority] = t.next;
    if (t.next)
      threads[t.next]->prev = t.prev;
    else
      tail[t.priority] = t.prev;
    if (!head[t.priority])
      bitmap[t.priority / 64] &= ~(1ULL << (t.priority % 64));
    t.prev = t.next = 0;
  }
  // Priority zero occupies the least significant bit; FIFO heads are stable
  // until an explicit rotate, priority change, block or exit.
  unsigned choose() const {
    if (bitmap[0])
      return head[std::countr_zero(bitmap[0])];
    if (bitmap[1])
      return head[64 + std::countr_zero(bitmap[1])];
    return 0;
  }
  bool allowed() const {
    const auto s = machine.cop0 ? machine.cop0->status : 0;
    return (s & 0x10001) == 0x10001 && !(s & 6);
  }
  void yield(bool final = false) {
    switch_fiber(&active().fiber, &dispatch, final);
  }
  void schedule() {
    if (interrupt_active || !allowed())
      return;
    // Raw SuspendThread can leave its caller running off the ready queue.
    // At the next scheduling boundary retain that provider until ResumeThread.
    while (!halted()) {
      if (active().suspended)
        wait_for_ready(active());
      else if (choose() != current)
        yield();
      else
        break;
    }
  }
  // Remain on a retained provider stack while idle. Callbacks may make a
  // different thread ready, but cannot return this wait until its own queue
  // state changes. No fabricated EE idle loop contributes instruction cost.
  void wait_for_ready(Thread &t) {
    while (!stopping && !t.cancelled &&
           (t.state != State::ready || t.suspended)) {
      if (choose()) {
        yield();
        continue;
      }
      auto *events = machine.hle->events;
      auto *clock = static_cast<EeClock *>(machine.clock_service);
      if (!allowed() || !events || !clock) {
        error =
            "EE scheduler deadlock: no ready thread or supported wake source";
        stopping = true;
        break;
      }
      auto synchronized = clock->update(machine);
      if (!synchronized) {
        error = synchronized.error().message;
        stopping = true;
        break;
      }
      const auto delivered = deliver(*t.cpu, true);
      // A newly ready thread may KExit while this delivery frame is parked.
      // Terminal draining is intentional and must not become a new error.
      if (stopping || t.cancelled)
        break;
      if (delivered) {
        if (error.empty())
          error = "EE idle interrupt delivery failed; reason=" +
                  std::to_string(delivered);
        stopping = true;
        break;
      }
      if ((t.state == State::ready && !t.suspended) || choose())
        continue;
      std::uint32_t causes = 0;
      if (machine.cop0->status & 0x400)
        for (unsigned cause = 0; cause < 15; ++cause)
          if (!intc.snapshot(cause).empty() ||
              (cause == 12 && helpers.timer3_handler()))
            causes |= 1u << cause;
      unsigned __int128 dma_status = 0;
      const bool sif_wake =
          machine.hle->sif_input_next && (machine.cop0->status & 0x800) &&
          !dmac.snapshot(5).empty() &&
          events->read(0x1000e010, 4, dma_status) == 0 &&
          (static_cast<std::uint32_t>(dma_status) & (1u << 21)) &&
          machine.hle->sif_input_next(machine.hle->time_sync_owner,
                                      machine.ee_cost_fp8);
      const bool vif1_wake = (machine.cop0->status & 0x800) &&
                             !dmac.snapshot(1).empty() &&
                             events->vif1_dma_wake();
      const bool gif_wake = (machine.cop0->status & 0x800) &&
                            !dmac.snapshot(2).empty() && events->gif_dma_wake();
      if (!events->next_interrupt_event(causes) && !sif_wake && !vif1_wake &&
          !gif_wake) {
        error =
            "EE scheduler deadlock: no ready thread or supported wake source";
        stopping = true;
        break;
      }
      if (cooperative) {
        runtime_wait = EeRuntimeWait{EeRuntimeWaitKind::guest_idle, 0};
        yield();
      }
      auto advanced = clock->idle(machine);
      if (!advanced) {
        error = advanced.error().message;
        stopping = true;
      }
    }
  }
  // Kernel structures are ordinary guest memory, never MMIO. Translation and
  // protection precede writes; a rejected structure cannot partially mutate.
  std::uint8_t *memory(std::uint64_t address, unsigned bytes, unsigned access,
                       unsigned alignment = 4) {
    std::uint32_t offset;
    if (address & (alignment - 1))
      return nullptr;
    const auto bank =
        reemotion_view_address(machine.memory, address, bytes, access, &offset);
    if (bank != 1 && bank != 2)
      return nullptr;
    if (access & 2)
      for (unsigned i = 0; i < machine.memory->protected_count; ++i) {
        const auto &p = machine.memory->protected_ranges[i];
        if (bank == p.bank && offset < p.end && p.begin < offset + bytes)
          return nullptr;
      }
    return (bank == 1 ? machine.memory->ram : machine.memory->scratchpad) +
           offset;
  }
  bool words(std::uint64_t address, std::span<std::uint32_t> out) {
    auto *p = memory(address, out.size() * 4, 4);
    if (!p)
      return false;
    for (unsigned i = 0; i < out.size(); ++i) {
      out[i] = 0;
      for (unsigned j = 0; j < 4; ++j)
        out[i] |= std::uint32_t(p[i * 4 + j]) << (j * 8);
    }
    return true;
  }
  bool write_words(std::uint32_t address,
                   std::span<const std::uint32_t> words) {
    auto *out = memory(address, words.size() * 4, 2);
    if (!out)
      return false;
    // Validate the whole guest record before the first byte is committed.
    for (unsigned i = 0; i < words.size(); ++i)
      for (unsigned j = 0; j < 4; ++j)
        out[i * 4 + j] = words[i] >> (j * 8);
    return true;
  }
  bool code(std::uint32_t pc) const {
    if (pc & 3)
      return false;
    std::uint32_t offset{};
    const auto bank = reemotion_view_address(machine.memory, pc, 4, 5, &offset);
    // Thread/callback validity is an executable-address property, not proof
    // that these bytes belonged to the startup compilation. Overlay and
    // uncompiled roots are selected against current bytes by the dispatcher.
    return bank == 1 || bank == 2;
  }
  static void thread_body(void *arg) {
    auto &t = *static_cast<Thread *>(arg);
#if __has_feature(address_sanitizer)
    finish_fiber(&t.fiber);
#endif
    auto &s = *t.owner;
    if (!s.halted() && t.suspended)
      s.wait_for_ready(t);
    // A ready fiber can be cancelled before its first activation. Enter only
    // the host bootstrap in that case; there is no guest call chain to unwind.
    const auto result =
        s.halted() ? REEMOTION_HLE_HOST_FAILURE : s.execute(s.opaque, *t.cpu);
    if (!s.stopping && !t.kernel_exit && !s.machine.hle->terminated &&
        s.error.empty())
      s.error = "EE thread stopped without ExitThread, ExitDeleteThread or "
                "KExit (reason " +
                std::to_string(result) + "); pc=" + std::to_string(t.cpu->pc);
    if (s.machine.hle->terminated || !s.error.empty())
      s.stopping = true;
    if (t.state == State::ready && !t.suspended)
      s.unlink(t);
    t.state = State::dormant;
    t.started = false;
    t.priority = t.initial_priority;
    t.suspended = false;
    if (t.cancelled)
      t.wait_sema = t.wakeups = 0;
    s.yield(true);
    std::abort();
  }
  void activate(Thread &t) {
    current = t.id;
    auto &h = *machine.hle;
    h.origin = t.cpu;
    h.context_id = t.cpu->context_id;
    h.lifecycle_generation = t.cpu->lifecycle_generation;
    // CU bits are processor state; per-thread bindings must reflect that bank.
    if (machine.cop0) {
      auto &f = t.cpu->state_features;
      if (f & REEMOTION_EE_COP1_ACCESS_BOUND)
        f = (f & ~std::uint64_t(REEMOTION_EE_COP1_ACCESS_ENABLED)) |
            ((machine.cop0->status & 0x20000000)
                 ? REEMOTION_EE_COP1_ACCESS_ENABLED
                 : 0);
      if (f & REEMOTION_EE_COP2_ACCESS_BOUND)
        f = (f & ~std::uint64_t(REEMOTION_EE_COP2_ACCESS_ENABLED)) |
            ((machine.cop0->status & 0x40000000)
                 ? REEMOTION_EE_COP2_ACCESS_ENABLED
                 : 0);
    }
    if (previous && previous != current)
      ++statistics.switches;
    previous = current;
  }
  void reap(Thread &t) {
    if (t.started)
      return;
    const auto id = t.id;
    // Guest/provider frames have returned and the final fiber transfer cannot
    // resume. Only the dispatcher may unmap that stack or destroy its CPU.
    t.stack.reset();
    if (!t.delete_on_exit)
      return;
    auto &h = *machine.hle;
    if (h.origin == t.cpu) {
      h.origin = &root;
      h.context_id = root.context_id;
      h.lifecycle_generation = root.lifecycle_generation;
    }
    if (current == id)
      current = 0;
    threads[id].reset();
  }
  static void dispatcher(void *arg) {
    auto &s = *static_cast<Impl *>(arg);
#if __has_feature(address_sanitizer)
    finish_fiber(&s.dispatch);
#endif
    for (;;) {
      if (s.runtime_wait) {
        const auto parked = s.current;
        switch_fiber(&s.dispatch, &s.owner);
        auto &t = *s.threads[parked];
        s.activate(t);
        switch_fiber(&s.dispatch, &t.fiber);
        s.reap(t);
        continue;
      }
      if (s.stopping) {
        // Resume suspended providers only to unwind terminally. No guest work
        // resumes; code, backings and every stack remain pinned until return.
        for (auto &t : s.threads)
          if (t && t->started) {
            s.activate(*t);
            switch_fiber(&s.dispatch, &t->fiber);
            s.reap(*t);
          }
        break;
      }
      if (s.reap_owner) {
        const auto owner = s.reap_owner;
        s.reap_owner = 0;
        // TerminateThread borrows the dispatcher only for terminal unwinding.
        // It must not run another guest or free a suspended provider stack.
        for (auto &t : s.threads)
          if (t && t->cancelled && t->started) {
            s.activate(*t);
            switch_fiber(&s.dispatch, &t->fiber);
            s.reap(*t);
          }
        if (s.stopping)
          continue;
        auto &t = *s.threads[owner];
        s.activate(t);
        switch_fiber(&s.dispatch, &t.fiber);
        s.reap(t);
        continue;
      }
      unsigned next = s.choose();
      // A formerly runnable thread can exit while every other fiber is in a
      // wait. Resume one provider solely to own idle event processing; it must
      // recheck its wait rather than return a spurious syscall completion.
      if (!next)
        for (const auto &t : s.threads)
          if (t && t->started &&
              (t->state == State::sleeping || t->state == State::semaphore ||
               t->suspended)) {
            next = t->id;
            break;
          }
      if (!next) {
        s.error =
            "EE scheduler deadlock: no ready thread or supported wake source";
        s.stopping = true;
        continue;
      }
      auto &t = *s.threads[next];
      s.activate(t);
      switch_fiber(&s.dispatch, &t.fiber);
      s.reap(t);
    }
    s.machine.hle->origin = &s.root;
    s.machine.hle->context_id = s.root.context_id;
    s.machine.hle->lifecycle_generation = s.root.lifecycle_generation;
    s.finished = true;
    switch_fiber(&s.dispatch, &s.owner, true);
    std::abort();
  }
  // Restart discards the old guest/host continuation and uses a new identity
  // generation; shared processor/device state is deliberately not cloned.
  bool start(Thread &t, std::uint32_t argument) {
    t.context = {};
    t.context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    t.context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    t.context.context_id = t.id;
    t.context.lifecycle_generation = ++generation;
    t.context.control_generation = 1;
    t.context.state_features = root.state_features;
    t.context.pc = t.function;
    t.context.gpr[4] = argument;
    t.context.gpr[28] = t.gp;
    t.context.gpr[29] = (t.guest_stack + t.stack_size - 32) & ~15U;
    t.context.gpr[30] = t.context.gpr[29];
    t.context.gpr[31] = root_return;
    t.cpu = &t.context;
    t.kernel_exit = false;
    t.delete_on_exit = false;
    t.cancelled = false;
    t.suspended = false;
    t.wakeups = 0;
    t.heap_end = 0;
    t.stack.emplace();
    if (!t.stack->allocate(host_stack_bytes, t.fiber, thread_body, &t))
      return false;
    t.started = true;
    enqueue(t);
    ++statistics.starts;
    support::log(support::LogLevel::debug, "ee-threads",
                 "Started thread {}; guest_pc={:#x} priority={}", t.id,
                 t.function, t.priority);
    return true;
  }
  std::uint64_t generation = 1;
  std::uint32_t deliver(ReEmotionEeContextV1 &cpu, bool waiting = false) {
    if (!current || &cpu != active().cpu || halted())
      return 4;
    if (interrupt_active ||
        (!waiting && (cpu.control_flags || cpu.pending_operation)) ||
        !allowed())
      return 0;
    const auto devices = machine.hle->devices;
    if (!devices.read || !devices.write)
      return 0;
    unsigned intc_sources{}, dma_sources{};
    if (machine.hle->read_interrupt_sources) {
      if (!machine.hle->read_interrupt_sources(machine.hle->time_sync_owner,
                                               intc_sources, dma_sources))
        return 4;
    } else {
      // Isolated/custom providers can keep their existing register interface.
      ReEmotionB128 pending{}, mask{}, dma{};
      if (devices.read(machine.memory, 0x1000f000, 4, &pending) ||
          devices.read(machine.memory, 0x1000f010, 4, &mask) ||
          devices.read(machine.memory, 0x1000e010, 4, &dma))
        return 4;
      intc_sources = unsigned(pending & mask);
      dma_sources = (unsigned(dma) & (unsigned(dma) >> 16) & 0x63ff) |
                    (unsigned(dma) & 0x8000);
    }
    const auto status = machine.cop0->status;
    const unsigned intc_pending = (status & 0x400) ? intc_sources & 0x7fff : 0;
    const unsigned dmac_pending = (status & 0x800) ? dma_sources : 0;
    if (!intc_pending && !dmac_pending)
      return 0;
    if ((intc_pending & (1u << 12)) && helpers.timer3_handler() &&
        !helpers.timer3_ready()) {
      error = "Installed kernel Timer3 dispatcher has no admitted resume hook";
      return REEMOTION_HLE_UNSUPPORTED;
    }
    // Reserve the kernel's final RAM page, excluded by automatic SetupThread.
    // Validate every candidate and destination before acknowledging a cause.
    constexpr unsigned stack_begin = (32U << 20) - 4096;
    auto *stack = memory(stack_begin, 4096, 6, 16);
    if (!stack)
      return 4;
    for (const auto &r : image.regions)
      if (r.memory_size &&
          std::uint64_t(r.physical_address) + r.memory_size > stack_begin &&
          r.physical_address < (32U << 20))
        return 3;
    for (const auto &t : threads)
      if (t && t->started && t->stack_size &&
          std::uint64_t(t->guest_stack) + t->stack_size > stack_begin &&
          t->guest_stack < (32U << 20))
        return 3;
    // Handler2 receives the interrupted guest EPC value, not a CPU pointer.
    // Idle delivery has no running guest instruction; do not expose the
    // retained wait's uncompleted syscall PC as an interrupted continuation.
    const auto interrupted_pc = waiting ? 0u : cpu.pc;
    const auto callback_address =
        std::uint64_t(std::int64_t(std::int32_t(interrupted_pc)));
    auto run_callback = [&](ReEmotionEeContextV1 &frame,
                            std::uint32_t &callback_status,
                            std::uint32_t return_pc) {
      if (!code(frame.pc)) {
        error = "Interrupt callback has no permitted executable entry: " +
                std::to_string(frame.pc);
        return 3u;
      }
      auto &t = active();
      auto *view = machine.memory;
      auto *mapping = view->mapping;
      const auto mapping_id = mapping->identity;
      const auto stage = mapping->stage;
      auto *cop0 = machine.cop0;
      const auto asid = cop0->entry_hi & 255;
      const auto saved_status = cop0->status;
      t.cpu = &frame;
      machine.hle->origin = &frame;
      cop0->status = callback_status;
      callback_return = return_pc;
      interrupt_active = true;
      idle_interrupt = waiting;
      const auto result = execute(opaque, frame);
      callback_status = cop0->status;
      idle_interrupt = false;
      interrupt_active = false;
      callback_return = EeThreads::interrupt_return_pc;
      t.cpu = &cpu;
      machine.hle->origin = &cpu;
      cop0->status = saved_status;
      cpu.service_sequence = frame.service_sequence;
      ++statistics.handlers;
      if (result != REEMOTION_HLE_DISPATCH || frame.pc != return_pc ||
          frame.control_flags || frame.pending_operation ||
          frame.context_id != cpu.context_id ||
          frame.lifecycle_generation != cpu.lifecycle_generation ||
          frame.control_generation != cpu.control_generation ||
          machine.memory != view || view->mapping != mapping ||
          mapping->identity != mapping_id || mapping->stage != stage ||
          machine.cop0 != cop0 || (cop0->entry_hi & 255) != asid) {
        error = "Guest interrupt handler failed to return; guest PC=" +
                std::to_string(frame.pc) + "; reason=" + std::to_string(result);
        return 4u;
      }
      return 0u;
    };
    auto dispatch_bank = [&](detail::EeInterruptHandlers &bank, unsigned bits,
                             unsigned address, bool reverse) {
      for (unsigned i = 0; i < 16; ++i) {
        const unsigned cause = reverse ? 15 - i : i;
        if (!(bits & (1u << cause)))
          continue;
        const auto handlers = bank.snapshot(cause);
        for (const auto &h : handlers)
          if (!code(h.address)) {
            error = "Interrupt handler has no permitted executable entry: " +
                    std::to_string(h.address);
            return 3u;
          }
        // Acknowledge before guest code, so newly raised events remain pending.
        if (devices.write(machine.memory, address, 4, 1u << cause, 0))
          return 4u;
        ++statistics.interrupts;
        if (&bank == &intc && cause == 12 && helpers.timer3_handler()) {
          auto frame = cpu;
          frame.control_flags = frame.branch_pc = frame.after_delay_pc = 0;
          frame.captured_target = frame.pending_operation = 0;
          frame.gpr[0] = 0;
          frame.gpr[29] = frame.gpr[30] = (32U << 20) - 16;
          auto invoke = [](void *opaque, ReEmotionEeContextV1 &frame,
                           std::uint32_t &status, std::uint32_t return_pc) {
            return (*static_cast<decltype(run_callback) *>(opaque))(
                frame, status, return_pc);
          };
          if (helpers.dispatch_timer3(frame, status, invoke, &run_callback)) {
            error = helpers.error() + "; " + error;
            return 4u;
          }
        }
        for (const auto &h : handlers) {
          if (!bank.contains(h))
            continue;
          auto frame = cpu;
          // A wait can suspend a syscall in a delay slot. Its control tuple
          // belongs to the outer invocation, never to the callback entry.
          frame.control_flags = frame.branch_pc = frame.after_delay_pc = 0;
          frame.captured_target = frame.pending_operation = 0;
          frame.pc = h.address;
          frame.gpr[0] = 0;
          frame.gpr[4] = cause;
          frame.gpr[5] = h.argument;
          frame.gpr[6] = callback_address;
          frame.gpr[28] = h.gp;
          frame.gpr[29] = frame.gpr[30] = (32U << 20) - 16;
          frame.gpr[31] = EeThreads::interrupt_return_pc;
          // HLE invokes the callback in kernel mode with IE/EIE clear. The
          // non-nested owner flag remains authoritative even after guest EI.
          auto callback_status = status & ~0x10019u;
          if (const auto failed = run_callback(frame, callback_status,
                                               EeThreads::interrupt_return_pc))
            return failed;
          if (std::int32_t(frame.gpr[2]) < 0)
            break;
        }
      }
      return 0u;
    };
    const auto delivered = dispatch_bank(dmac, dmac_pending, 0x1000e010, true);
    const auto result =
        delivered ? delivered
                  : dispatch_bank(intc, intc_pending, 0x1000f000, false);
    // iSignal/iWakeup publish readiness only after handler return. A selected
    // thread may KExit while this frame is suspended; resume only to unwind.
    if (!result && !waiting)
      schedule();
    return halted() ? 4 : result;
  }
  std::uint32_t
  service(std::span<const std::uint32_t, 5> args, unsigned code,
          ReEmotionServiceReplyV1 &reply,
          std::optional<detail::KernelCallRegisters> registers = {}) {
    if (halted())
      return 4;
#if REEMOTION_ENABLE_PROFILING
    const auto requested_code = code;
#endif
    const bool measured_entry = !interrupt_active && std::int32_t(code) >= 0;
    if (interrupt_active) {
      // Only explicitly nonblocking interrupt services may mutate queues.
      switch (code) {
      case unsigned(-0x2a):
      case unsigned(-0x34):
      case unsigned(-0x36):
      case unsigned(-0x2c):
      case unsigned(-0x2e):
      case unsigned(-0x38):
      case unsigned(-0x3a):
      case unsigned(-0x43):
      case unsigned(-0x46):
      case unsigned(-0x31):
      case unsigned(-0x48):
      case unsigned(-0x1a):
      case unsigned(-0x1b):
      case unsigned(-0x1c):
      case unsigned(-0x1d):
      case unsigned(-0x5c):
      case unsigned(-0x5d):
      case unsigned(-0x5e):
      case unsigned(-0x5f):
      case unsigned(-0x70):
      case unsigned(-0x71):
      case unsigned(-0x76):
      case unsigned(-0x77):
      case unsigned(-0x78):
      case unsigned(-0xfd):
      case unsigned(-0xff):
      case 0x2f:
      case unsigned(-0x2f):
      case 0x10:
      case 0x11:
      case 0x12:
      case 0x13:
        break;
      default:
        return 3;
      }
    }
    // SDK thread/semaphore interrupt entries have distinct syscall numbers;
    // they are not the negation of the ordinary service's selector.
    const bool interrupt_priority = code == std::uint32_t(-0x2a);
    const bool interrupt_release = code == std::uint32_t(-0x2e);
    const bool interrupt_resume = code == std::uint32_t(-0x3a);
    switch (code) {
    case std::uint32_t(-0x2a):
      code = 0x29;
      break;
    case std::uint32_t(-0x38):
      code = 0x37;
      break;
    case std::uint32_t(-0x3a):
      code = 0x39;
      break;
    case std::uint32_t(-0x70):
      code = 0x70;
      break;
    case std::uint32_t(-0x71):
      code = 0x71;
      break;
    case std::uint32_t(-0x5c):
      code = 0x5c;
      break;
    case std::uint32_t(-0x5d):
      code = 0x5d;
      break;
    case std::uint32_t(-0x5e):
      code = 0x5e;
      break;
    case std::uint32_t(-0x5f):
      code = 0x5f;
      break;
    case std::uint32_t(-0x2e):
      code = 0x2d;
      break;
    case std::uint32_t(-0x2f):
      code = 0x2f;
      break;
    case std::uint32_t(-0x34):
      code = 0x33;
      break;
    case std::uint32_t(-0x36):
      code = 0x35;
      break;
    case std::uint32_t(-0x2c):
      code = 0x2b;
      break;
    case std::uint32_t(-0x43):
      code = 0x42;
      break;
    case std::uint32_t(-0x46):
      code = 0x45;
      break;
    case std::uint32_t(-0x31):
      code = 0x30;
      break;
    case std::uint32_t(-0x48):
      code = 0x47;
      break;
    default:
      break;
    }
    if (code == std::uint32_t(-0x1a) || code == std::uint32_t(-0x1b) ||
        code == std::uint32_t(-0x1c) || code == std::uint32_t(-0x1d) ||
        code == std::uint32_t(-0x76) || code == std::uint32_t(-0x77) ||
        code == std::uint32_t(-0x78))
      code = 0u - code;
    std::uint64_t issued{};
    auto pay_total = [&](std::uint64_t total) {
      if (total <= issued)
        return true;
      // Isolated scheduler tests may omit timing; product sessions bind the
      // same Machine clock used by ordinary native/interpreted EE execution.
      if (machine.clock_service) {
        const auto before = machine.ee_cost_fp8;
        const auto status =
            consume_ee_cost(machine, total - issued, reemotion_ee_clock_v2);
        const auto accepted = machine.ee_cost_fp8 - before;
        statistics.kernel_cost_fp8 += accepted;
#if REEMOTION_ENABLE_PROFILING
        if (accepted)
          profiling::point(profiling::PointKind::hle, accepted, requested_code);
#endif
        if (status) {
          error = "EE HLE tick budget failed after admission";
          stopping = true;
          return false;
        }
      }
      issued = total;
      return true;
    };
    if ((ee_kernel_cycles::builtin(code) || helpers.has(code)) &&
        !pay_total(ee_kernel_cycles::admission))
      return REEMOTION_HLE_HOST_FAILURE;
    if (auto action = helpers.invoke(code, args, reply, registers)) {
      if (*action == REEMOTION_HLE_HOST_FAILURE && !helpers.error().empty())
        error = helpers.error();
      return *action;
    }
    if (code == 0x7c)
      return helpers.deci2(args[0], args[1], reply);
    auto &t = active();
    auto a = [&](unsigned n) { return args[n]; };
    auto result = [&](std::int32_t value,
                      std::uint64_t total = ee_kernel_cycles::admission) {
      reply.result_lo = std::uint64_t(std::int64_t(value));
      reply.progress = REEMOTION_HLE_COMPLETED;
      reply.payload = 1;
      if (!pay_total(total))
        return unsigned(REEMOTION_HLE_HOST_FAILURE);
      return 0U;
    };
    auto thread = [&](unsigned id) -> Thread * {
      return id && id < threads.size() && threads[id] ? &*threads[id] : nullptr;
    };
    if (code == 4) {
      machine.hle->exit_code = std::bit_cast<std::int32_t>(args[0]);
      machine.hle->terminated = true;
      reply.progress = REEMOTION_HLE_COMPLETED;
      support::log(support::LogLevel::info, "hle",
                   "KExit accepted; exit_code={}", machine.hle->exit_code);
      return REEMOTION_HLE_TERMINATED;
    }
    if (code == 0x3c) {
      auto base = a(1);
      const auto size = a(2), args_address = a(3), epilog = a(4);
      // The SDK's -1 sentinel places the root stack below the kernel's final
      // 4 KiB reserve. Validate every destination before committing bootstrap.
      if (base == UINT32_MAX) {
        constexpr auto top = REEMOTION_STUB_RAM_BYTES - 4096u;
        if (size > top)
          return 3;
        base = top - size;
        for (const auto &region : image.regions)
          if (region.memory_size && region.physical_address < top &&
              std::uint64_t(region.physical_address) + region.memory_size >
                  base)
            return 3;
      }
      auto *argument_output = memory(args_address, arguments.encoded_size(), 2);
      if (registered || size < 0x2c0 || (base & 15) || (size & 15) ||
          std::uint64_t(base) + size > (1ULL << 32) || !memory(base, size, 6) ||
          !argument_output || !code_address(epilog))
        return 3;
      auto written =
          arguments.write(std::as_writable_bytes(std::span(
                              argument_output, arguments.encoded_size())),
                          args_address);
      if (!written)
        return 3;
      t.guest_stack = base;
      t.stack_size = size;
      t.gp = a(0);
      root_return = epilog;
      registered = true;
      return result((base + size - 0x2a0) & ~15U);
    }
    if (code == 0x10) {
      if (!helpers.admits_code(a(1)))
        return result(-1);
      return result(intc.add(a(0), a(1), a(2), a(3), a(4)));
    }
    if (code == 0x11)
      return result(intc.remove(a(0), a(1)));
    if (code == 0x12) {
      if (!helpers.admits_code(a(1)))
        return result(-1);
      return result(dmac.add(a(0), a(1), a(2), a(3), a(4)));
    }
    if (code == 0x13)
      return result(dmac.remove(a(0), a(1)));
    if (code == 0x16 || code == 0x17 || code == 0x1c || code == 0x1d) {
      auto changed = detail::EeDmacHandlers::set_enabled(
          *machine.memory, machine.hle->devices, a(0),
          code == 0x16 || code == 0x1c);
      return changed ? result(*changed) : changed.error();
    }
    if (code == 0x14 || code == 0x15 || code == 0x1a || code == 0x1b) {
      auto changed = detail::EeIntcHandlers::set_enabled(
          *machine.memory, machine.hle->devices, a(0),
          code == 0x14 || code == 0x1a);
      return changed ? result(*changed) : changed.error();
    }
    // The handler-specific enable/disable calls share the controller mask
    // semantics in this serialized profile. They do not invoke a callback or
    // alter the registered handler queue; the interrupt aliases are admitted
    // above and follow the same checked device path.
    if (code == 0x5c || code == 0x5d) {
      auto changed = detail::EeIntcHandlers::set_enabled(
          *machine.memory, machine.hle->devices, a(0), code == 0x5c);
      return changed ? result(*changed) : changed.error();
    }
    if (code == 0x5e || code == 0x5f) {
      auto changed = detail::EeDmacHandlers::set_enabled(
          *machine.memory, machine.hle->devices, a(0), code == 0x5e);
      return changed ? result(*changed) : changed.error();
    }
    if (code == 0x76 || code == 0x77) {
      auto *dma = machine.hle->sif_dma;
      if (!dma)
        return REEMOTION_HLE_UNSUPPORTED;
      if (code == 0x76)
        return result(dma->sif_dma_status(a(0)));
      if (!a(1) || a(1) > 32)
        return result(0); // No request queued for an invalid descriptor count.
      std::array<std::uint32_t, 128> raw{};
      if (!words(a(0), std::span(raw).first(a(1) * 4)))
        return REEMOTION_HLE_UNSUPPORTED;
      std::array<SifDmaDescriptor, 32> descriptors{};
      for (unsigned i = 0; i < a(1); ++i) {
        const auto *d = raw.data() + i * 4;
        if (!d[2] || d[2] > 0xffffu * 16)
          return REEMOTION_HLE_UNSUPPORTED;
        const auto bytes = (d[2] + 15) & ~15u;
        std::uint32_t offset{};
        // CPU aliases/static stages select the backing before handing a DMA
        // offset to the device. Device/MMIO sources cannot enter this path.
        const auto bank =
            reemotion_view_address(machine.memory, d[0], bytes, 4, &offset);
        if ((d[0] & 15) || (bank != 1 && bank != 2))
          return REEMOTION_HLE_UNSUPPORTED;
        descriptors[i] = {std::uint32_t(offset) | (bank == 2 ? 0x80000000u : 0),
                          d[1], d[2], d[3]};
      }
      std::uint32_t transaction{};
      const auto status =
          dma->submit_sif1(std::span(descriptors).first(a(1)), transaction);
      if (status) {
        support::log(support::LogLevel::debug, "sif",
                     "SIF1 submission rejected; status={} count={}", status,
                     a(1));
        return status;
      }
      const auto action = result(std::int32_t(transaction));
      // Acceptance and channel completion have committed before polling input.
      // A peer failure is terminal Completed work, never a retryable send.
      const auto *hle = machine.hle;
      if (hle->synchronize_time && !hle->synchronize_time(hle->time_sync_owner))
        return REEMOTION_HLE_HOST_FAILURE;
      return action;
    }
    if (code == 0x6b) {
      const auto devices = machine.hle->devices;
      if (!devices.read || !devices.write)
        return REEMOTION_HLE_UNSUPPORTED;
      ReEmotionB128 control{};
      auto status = devices.read(machine.memory, 0x1000c000, 4, &control);
      if (status)
        return status <= 4 ? status : 4u;
      if (control & 0x100) {
        // Stop accepting new SIF0 input without acknowledging completion or
        // discarding bytes already committed by an earlier receive batch.
        status = devices.write(machine.memory, 0x1000c000, 4,
                               std::uint32_t(control) & ~0x100u, 0);
        if (status)
          return status <= 4 ? status : 4u;
      }
      reply.progress = REEMOTION_HLE_COMPLETED;
      reply.payload = 0;
      return REEMOTION_HLE_RESUME;
    }
    if (code == 0x78) {
      const auto devices = machine.hle->devices;
      if (!devices.write)
        return REEMOTION_HLE_UNSUPPORTED;
      const auto status =
          devices.write(machine.memory, 0x1000c000, 4, 0x184, 0);
      if (status)
        return status <= 4 ? status : 4u;
      // The SDK declares a void service. Arming is complete even while the
      // channel waits for peer input; neither v0 nor IOP-ready flags change.
      reply.progress = REEMOTION_HLE_COMPLETED;
      reply.payload = 0;
      return REEMOTION_HLE_RESUME;
    }
    if (code == 0x79 || code == 0x7a) {
      const auto reg = a(0);
      if (reg >= 0x80000000 && reg <= 0x80000002) {
        auto &value = sif_system[reg - 0x80000000];
        if (code == 0x79) {
          value = a(1);
          return result(0);
        }
        return result(std::bit_cast<std::int32_t>(value));
      }
      if (!reg || reg > 4)
        return REEMOTION_HLE_UNSUPPORTED;
      const auto address = 0x1000f200u + (reg - 1) * 16;
      const auto devices = machine.hle->devices;
      if (code == 0x79) {
        if (!devices.write)
          return REEMOTION_HLE_UNSUPPORTED;
        const auto status = devices.write(machine.memory, address, 4, a(1), 0);
        return status ? (status <= 4 ? status : 4u) : result(0);
      }
      if (!devices.read)
        return REEMOTION_HLE_UNSUPPORTED;
      ReEmotionB128 value{};
      const auto status = devices.read(machine.memory, address, 4, &value);
      return status ? (status <= 4 ? status : 4u)
                    : result(std::bit_cast<std::int32_t>(std::uint32_t(value)));
    }
    // Configuration/cache/RAM queries do not require thread bootstrap.
    if (!registered && code != 0x64 && code != 0x6f && code != 0x7f &&
        code != 0x4a && code != 0x4b)
      return 3;
    switch (code) {
    case 0x3d: {
      // SetupHeap reports a limit; libc still owns allocation. The sentinel
      // ends at this thread's stack base, never at the host execution stack.
      const std::uint64_t end =
          a(1) == UINT32_MAX ? t.guest_stack : std::uint64_t(a(0)) + a(1);
      if (end > UINT32_MAX || end < a(0) ||
          !memory(a(0), end > a(0) ? unsigned(end - a(0)) : 1u, 6, 1))
        return 3;
      t.heap_end = std::uint32_t(end);
      return result(t.heap_end);
    }
    case 0x3e:
      return result(t.heap_end, measured_entry ? ee_kernel_cycles::end_of_heap
                                               : ee_kernel_cycles::admission);
    case 2: {
      // Select the requested virtual CRT clock and interlace/frame mode.
      // Guest gsKit still owns DISPLAY/PMODE and the remaining SMODE1 bits.
      if (a(0) > 1 || (a(1) != 2 && a(1) != 3) || a(2) > 1 ||
          !machine.hle->devices.write || !machine.hle->devices.read)
        return 3;
      ReEmotionB128 smode1{};
      auto status =
          machine.hle->devices.read(machine.memory, 0x12000010, 8, &smode1);
      if (status)
        return status;
      status = machine.hle->devices.write(
          machine.memory, 0x12000010, 8,
          (std::uint64_t(smode1) & ~(3ULL << 13)) | (std::uint64_t(a(1)) << 13),
          0);
      if (status)
        return status;
      status = machine.hle->devices.write(machine.memory, 0x12000020, 8,
                                          a(0) | (a(2) << 1), 0);
      if (status)
        return status;
      reply.progress = REEMOTION_HLE_COMPLETED;
      return 0;
    }
    case 0x80: {
      if (a(0) != 2 && a(0) != 3)
        return 3;
      std::array<std::uint8_t *, 4> outputs{};
      for (unsigned i = 0; i < 4; ++i) {
        outputs[i] = memory(a(i + 1), 4, 2);
        if (!outputs[i] || (a(i + 1) & 3))
          return 3;
      }
      for (auto *p : outputs)
        std::fill_n(p, 4, 0);
      reply.progress = REEMOTION_HLE_COMPLETED;
      return 0;
    }
    case 0x70:
    case 0x71: {
      auto devices = machine.hle->devices;
      if (!devices.read || (code == 0x71 && !devices.write))
        return 3;
      ReEmotionB128 old{};
      auto status = devices.read(machine.memory, 0x12001010, 8, &old);
      if (status)
        return status;
      if (code == 0x71) {
        status = devices.write(machine.memory, 0x12001010, 8, a(0), 0);
        if (status)
          return status;
        reply.progress = REEMOTION_HLE_COMPLETED;
        return 0;
      }
      return result(std::int32_t(old));
    }
    case 0x64:
      // Coherent serialized backings need no host cache instruction. This
      // service cannot make modified guest code valid or unprotect it.
      if (a(0) > 3)
        return 3;
      reply.progress = REEMOTION_HLE_COMPLETED;
      return 0;
    case 0x7f:
      return result(REEMOTION_STUB_RAM_BYTES,
                    measured_entry ? ee_kernel_cycles::get_memory_size
                                   : ee_kernel_cycles::admission);
    case 0x4a: {
      std::array<std::uint32_t, 1> config{};
      if (!words(a(0), config))
        return 2;
      osd_config = config[0];
      reply.progress = REEMOTION_HLE_COMPLETED;
      return 0;
    }
    case 0x4b: {
      auto *out = memory(a(0), 4, 2);
      if (!out)
        return 2;
      if (!pay_total(measured_entry ? ee_kernel_cycles::get_osd_config
                                    : ee_kernel_cycles::admission))
        return REEMOTION_HLE_HOST_FAILURE;
      for (unsigned i = 0; i < 4; ++i)
        out[i] = osd_config >> (8 * i);
      reply.progress = REEMOTION_HLE_COMPLETED;
      return 0;
    }
    case 0x6f: {
      // OSD configuration is a host policy in the no-GS startup profile.
      // Return a deterministic zero-filled view while honoring the guest
      // address, size and offset checks of GetOsdConfigParam2.
      const auto address = a(0);
      const auto size = a(1);
      const auto offset = a(2);
      if (size > 4 || offset > 4 || std::uint64_t(offset) + size > 4)
        return result(-1);
      auto *out = memory(address, size ? size : 1, 2);
      if (!out)
        return 2;
      for (std::uint32_t i = 0; i < size; ++i)
        out[i] = static_cast<std::uint8_t>((osd_config >> (8 * (offset + i))) &
                                           0xff);
      reply.progress = REEMOTION_HLE_COMPLETED;
      return 0;
    }
    case 0x20: {
      std::array<std::uint32_t, 9> p{};
      if (!words(a(0), p))
        return 2;
      if (!code_address(p[1]) || p[5] >= 128 || p[3] < 64 || (p[2] & 15) ||
          (p[3] & 15) || !memory(p[2], p[3], 6))
        return result(-1);
      for (unsigned id = 2; id < threads.size(); ++id)
        if (!threads[id]) {
          auto &child = threads[id].emplace();
          child.owner = this;
          child.id = id;
          child.function = p[1];
          child.guest_stack = p[2];
          child.stack_size = p[3];
          child.gp = p[4];
          // SDK input status/current priority are observations, not startup
          // state. Attr/option are opaque metadata in the FIFO HLE profile.
          child.attributes = p[7];
          child.option = p[8];
          child.priority = child.initial_priority = p[5];
          return result(id);
        }
      return result(-1);
    }
    case 0x21: {
      auto *child = thread(a(0));
      if (!child || child == &t || child->state != State::dormant ||
          child->started)
        return result(-1);
      threads[a(0)].reset();
      return result(a(0));
    }
    case 0x22: {
      auto *child = thread(a(0));
      if (!child || child->state != State::dormant || child->started)
        return result(-1);
      if (!root_return || !start(*child, a(1)))
        return 4;
      const auto action = result(child->id);
      schedule();
      return halted() ? 4 : action;
    }
    case 0x23:
    case 0x24:
      if (!t.suspended)
        unlink(t);
      t.state = State::finishing;
      t.kernel_exit = true;
      t.delete_on_exit = code == 0x24;
      reply.progress = 1;
      return 5;
    case 0x25: {
      auto *child = thread(a(0));
      if (!child || child == &t || !child->started || child->cancelled)
        return result(-1);
      if (child->state == State::semaphore) {
        auto *sema = child->wait_sema < semas.size() && semas[child->wait_sema]
                         ? &*semas[child->wait_sema]
                         : nullptr;
        if (!sema || std::find(sema->waiters.begin(), sema->waiters.end(),
                               child->id) == sema->waiters.end())
          return REEMOTION_HLE_HOST_FAILURE;
        sema->waiters.erase(
            std::find(sema->waiters.begin(), sema->waiters.end(), child->id));
        child->wait_sema = 0;
      } else if (child->state == State::ready && !child->suspended)
        unlink(*child);
      child->state = State::finishing;
      child->kernel_exit = child->cancelled = true;
      const auto id = child->id;
      reap_owner = current;
      yield();
      // The target is dormant and its frames are gone before this succeeds.
      // Its cancelled wait did not complete or consume a semaphore signal.
      return halted() ? 4 : result(id);
    }
    case 0x29: {
      auto *child = thread(a(0) ? a(0) : idle_interrupt ? 0 : current);
      if (!child || a(1) >= 128)
        return result(-1);
      const auto old = child->priority;
      const bool ready = child->state == State::ready && !child->suspended;
      if (ready)
        unlink(*child);
      child->priority = a(1);
      if (ready)
        enqueue(*child);
      result(old);
      // Interrupt entries publish queue changes without selecting a thread,
      // even when invoked outside an interrupt callback.
      if (!interrupt_priority)
        schedule();
      return halted() ? 4 : 0;
    }
    case 0x2b: {
      const auto priority = a(0);
      if (priority >= 128)
        return result(-1);
      if (head[priority]) {
        auto &first = *threads[head[priority]];
        unlink(first);
        enqueue(first);
      }
      result(priority);
      schedule();
      return halted() ? 4 : 0;
    }
    case 0x2f:
      // The retained wait owns a host stack, not a running guest thread. Zero
      // denotes the idle execution identity without allocating a guest fiber.
      return result(idle_interrupt ? 0 : current,
                    measured_entry ? ee_kernel_cycles::get_thread_id
                                   : ee_kernel_cycles::admission);
    case 0x2d: {
      auto *child = thread(a(0));
      if (!child ||
          (child->state != State::sleeping && child->state != State::semaphore))
        return result(-1);
      if (child->state == State::semaphore) {
        auto *sema = child->wait_sema < semas.size() && semas[child->wait_sema]
                         ? &*semas[child->wait_sema]
                         : nullptr;
        if (!sema || std::find(sema->waiters.begin(), sema->waiters.end(),
                               child->id) == sema->waiters.end())
          return REEMOTION_HLE_HOST_FAILURE;
        sema->waiters.erase(
            std::find(sema->waiters.begin(), sema->waiters.end(), child->id));
      }
      // Forced release completes the retained wait with an error, without
      // consuming a signal or altering separately posted SleepThread wakes.
      child->wait_sema = 0;
      child->wait_result = -1;
      enqueue(*child);
      ++statistics.wakes;
      result(child->id);
      if (!interrupt_release)
        schedule();
      return halted() ? REEMOTION_HLE_HOST_FAILURE : 0;
    }
    case 0x30: {
      // TH_SELF has no user-thread record during idle callbacks. Explicit IDs
      // can still observe the suspended owner without treating it as running.
      const auto id = a(0) ? a(0) : (idle_interrupt ? 0 : current);
      if (id >= threads.size())
        return result(-1);
      const auto *queried = thread(id);
      if (!queried)
        return result(0);
      const bool ready = queried->state == State::ready;
      const bool asleep = queried->state == State::sleeping;
      const bool semaphore = queried->state == State::semaphore;
      const std::uint32_t status =
          ready ? (queried->suspended
                       ? 8
                       : (id == current && !idle_interrupt ? 1 : 2))
                : (asleep || semaphore ? (queried->suspended ? 12 : 4) : 16);
      if (a(1)) {
        const std::array<std::uint32_t, 12> fields{
            status,
            queried->function,
            queried->guest_stack,
            queried->stack_size,
            queried->gp,
            queried->initial_priority,
            queried->priority,
            queried->attributes,
            queried->option,
            asleep ? 1u : (semaphore ? 2u : 0u),
            semaphore ? queried->wait_sema : 0u,
            queried->wakeups};
        if (!write_words(a(1), fields))
          return REEMOTION_HLE_GUEST_FAULT;
      }
      return result(status, measured_entry && id == current && ready
                                ? ee_kernel_cycles::refer_current_thread
                                : ee_kernel_cycles::admission);
    }
    case 0x32:
      // A posted wake is consumed without blocking. A true wait completes only
      // on resumption of this retained call, never when it is queued.
      if (t.wakeups) {
        --t.wakeups;
        return result(current);
      }
      if (!allowed())
        return 3;
      if (!t.suspended)
        unlink(t);
      t.state = State::sleeping;
      t.wait_result = current;
      ++statistics.waits;
      wait_for_ready(t);
      return halted() ? 4 : result(t.wait_result);
    case 0x33: {
      auto *child = thread(a(0));
      if (!child ||
          (child == &t && !(interrupt_active && t.state == State::sleeping)) ||
          child->state == State::dormant || child->wakeups == UINT32_MAX)
        return result(-1);
      if (child->state == State::sleeping) {
        enqueue(*child);
        ++statistics.wakes;
      } else
        ++child->wakeups;
      result(child->id);
      schedule();
      return halted() ? 4 : 0;
    }
    case 0x35: {
      auto *child = thread(a(0) ? a(0) : current);
      if (!child)
        return result(-1);
      const auto old = child->wakeups;
      child->wakeups = 0;
      return result(old);
    }
    case 0x37: {
      auto *child = thread(a(0));
      if (!child || !child->started || child->suspended || child->cancelled)
        return result(-1);
      if (child->state == State::ready)
        unlink(*child);
      child->suspended = true;
      // Both original EE entries omit rescheduling. SDK iSuspendThread sends
      // self-suspension to its top thread instead of depending on that bug.
      return result(child->id);
    }
    case 0x39: {
      auto *child = thread(a(0));
      if (!child || (child == &t && !idle_interrupt) || !child->started ||
          !child->suspended || child->cancelled)
        return result(-1);
      child->suspended = false;
      if (child->state == State::ready)
        enqueue(*child);
      result(child->id);
      if (!interrupt_resume)
        schedule();
      return halted() ? REEMOTION_HLE_HOST_FAILURE : 0;
    }
    case 0x40: {
      std::array<std::uint32_t, 6> p{};
      if (!words(a(0), p))
        return 2;
      if (!p[1] || p[1] > INT32_MAX || p[2] > p[1])
        return result(-1);
      for (unsigned id = 1; id < semas.size(); ++id)
        if (!semas[id]) {
          semas[id].emplace();
          semas[id]->maximum = p[1];
          semas[id]->count = semas[id]->initial = p[2];
          // Only max/init determine creation. count/wait_threads are query
          // fields; options are metadata, not an invented scheduling policy.
          semas[id]->attributes = p[4];
          semas[id]->option = p[5];
          return result(id, measured_entry ? ee_kernel_cycles::create_sema
                                           : ee_kernel_cycles::admission);
        }
      return result(-1);
    }
    case 0x47: {
      const auto id = a(0);
      const auto *s =
          id && id < semas.size() && semas[id] ? &*semas[id] : nullptr;
      if (!s)
        return result(-1);
      const std::array<std::uint32_t, 6> fields{
          s->count,      s->maximum, s->initial, unsigned(s->waiters.size()),
          s->attributes, s->option};
      if (!write_words(a(1), fields))
        return REEMOTION_HLE_GUEST_FAULT;
      return result(id);
    }
    case 0x41:
    case 0x42:
    case 0x44:
    case 0x45: {
      const auto id = a(0);
      auto *s = id && id < semas.size() && semas[id] ? &*semas[id] : nullptr;
      if (!s)
        return result(-1);
      if (code == 0x44 || code == 0x45) {
        if (s->count) {
          if (!pay_total(measured_entry
                             ? (code == 0x44
                                    ? ee_kernel_cycles::wait_sema_available
                                    : ee_kernel_cycles::poll_sema_available)
                             : ee_kernel_cycles::admission))
            return REEMOTION_HLE_HOST_FAILURE;
          --s->count;
          return result(id);
        }
        if (code == 0x45)
          return result(-1, measured_entry ? ee_kernel_cycles::poll_sema_empty
                                           : ee_kernel_cycles::admission);
        if (!allowed())
          return 3;
        if (s->waiters.full())
          return REEMOTION_HLE_HOST_FAILURE;
        s->waiters.push_back(current);
        t.wait_sema = id;
        if (!t.suspended)
          unlink(t);
        t.state = State::semaphore;
        ++statistics.waits;
        wait_for_ready(t);
        return halted() ? 4 : result(t.wait_result);
      }
      if (code == 0x42 && s->waiters.empty()) {
        if (s->count == s->maximum)
          return result(-1);
        if (!pay_total(measured_entry ? ee_kernel_cycles::signal_sema_no_waiter
                                      : ee_kernel_cycles::admission))
          return REEMOTION_HLE_HOST_FAILURE;
        ++s->count;
        return result(id);
      }
      if (code == 0x41 && s->waiters.empty() &&
          !pay_total(measured_entry ? ee_kernel_cycles::delete_sema_no_waiter
                                    : ee_kernel_cycles::admission))
        return REEMOTION_HLE_HOST_FAILURE;
      do {
        if (s->waiters.empty())
          break;
        auto &w = *threads[s->waiters.front()];
        s->waiters.pop_front();
        // Own the completion value before publishing readiness; the waiter
        // reads it only after this scheduler selects its saved continuation.
        w.wait_sema = 0;
        w.wait_result = code == 0x41 ? -1 : id;
        enqueue(w);
        ++statistics.wakes;
      } while (code == 0x41);
      if (code == 0x41)
        semas[id].reset();
      result(id);
      schedule();
      return halted() ? 4 : 0;
    }
    default:
      return 3;
    }
  }
  bool code_address(std::uint32_t pc) const { return code(pc); }
};
EeThreads::EeThreads(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
EeThreads::~EeThreads() {
  if (impl_->ran && !impl_->finished)
    std::abort();
}
Result<std::unique_ptr<EeThreads>>
EeThreads::create(ReEmotionMachineV1 &m, ReEmotionEeContextV1 &c,
                  const GuestImage &g, Execute e, void *o,
                  std::span<const std::string> arguments) {
#if !defined(__linux__) || !defined(__x86_64__)
  return failure(Error{{}, "Retained EE fibers require Linux x86_64"});
#else
  if (!m.memory || !m.hle || !m.memory->mapping)
    return failure(Error{{}, "EE scheduler requires a live Machine binding"});
  auto launch = EeLaunchArguments::create(arguments);
  if (!launch)
    return failure(std::move(launch).take_error());
  unsigned long shadow = 0;
  if (::syscall(SYS_arch_prctl, 0x5005, &shadow) == 0 && shadow)
    return failure(
        Error{{}, "EE fibers do not support active CET shadow stacks"});
  auto s = std::make_unique<Impl>(m, c, g, e, o, std::move(*launch));
  auto &t = s->threads[1].emplace();
  t.owner = s.get();
  t.id = 1;
  t.function = c.pc;
  t.cpu = &c;
  t.started = true;
  t.stack.emplace();
  if (!t.stack->allocate(Impl::host_stack_bytes, t.fiber, Impl::thread_body,
                         &t) ||
      !s->dispatcher_stack.allocate(256U << 10, s->dispatch, Impl::dispatcher,
                                    s.get()))
    return failure(Error{{}, "Cannot allocate guarded EE fiber stacks"});
  s->enqueue(*s->threads[1]);
  return std::unique_ptr<EeThreads>(new EeThreads(std::move(s)));
#endif
}
Result<void> EeThreads::run() {
  if (impl_->ran)
    return failure(Error{{}, "EE scheduler run may only be entered once"});
  impl_->ran = true;
#if __has_feature(thread_sanitizer)
  impl_->owner.sanitizer = __tsan_get_current_fiber();
#endif
  switch_fiber(&impl_->owner, &impl_->dispatch);
  if (!impl_->error.empty())
    return failure(Error{{}, impl_->error});
  return {};
}
Result<std::optional<EeRuntimeWait>> EeThreads::resume() {
  auto &s = *impl_;
  if (s.in_guest || (s.ran && !s.cooperative))
    return failure(Error{{}, "EE executor is already driven synchronously"});
  if (s.finished) {
    if (!s.error.empty())
      return failure(Error{{}, s.error});
    return std::optional<EeRuntimeWait>{};
  }
  s.ran = s.cooperative = true;
  s.runtime_wait.reset();
#if __has_feature(thread_sanitizer)
  s.owner.sanitizer = __tsan_get_current_fiber();
#endif
  s.in_guest = true;
  switch_fiber(&s.owner, &s.dispatch);
  s.in_guest = false;
  if (s.finished && !s.error.empty())
    return failure(Error{{}, s.error});
  return s.runtime_wait;
}
bool EeThreads::cooperative_running() const noexcept {
  return impl_->cooperative && impl_->in_guest;
}
void EeThreads::wait_runtime(EeRuntimeWait wait) {
  if (!cooperative_running() || impl_->runtime_wait)
    std::abort();
  impl_->runtime_wait = wait;
  impl_->yield();
}
std::uint32_t EeThreads::syscall(ReEmotionEeContextV1 &c, std::uint32_t code,
                                 ReEmotionServiceReplyV1 &reply) {
  if (!impl_->current || &c != impl_->active().cpu)
    return 4;
  std::array<std::uint32_t, 5> args{
      std::uint32_t(c.gpr[4]), std::uint32_t(c.gpr[5]), std::uint32_t(c.gpr[6]),
      std::uint32_t(c.gpr[7]), std::uint32_t(c.gpr[8])};
  if ((code == 0x10 || code == 0x12) && !has_syscall_override(code))
    args[4] = std::uint32_t(c.gpr[28]);
  const auto action =
      impl_->service(args, code, reply,
                     detail::KernelCallRegisters{std::uint64_t(c.gpr[29]),
                                                 std::uint64_t(c.gpr[28])});
  if (reply.payload) {
    c.gpr[2] = (c.gpr[2] & (~ReEmotionB128(0) << 64)) | reply.result_lo;
    reply.flags = REEMOTION_HLE_CONTEXT_WRITTEN;
  }
  reply.payload = 0;
  reply.result_lo = 0;
  return action;
}
std::uint32_t EeThreads::service(std::uint64_t identity,
                                 std::uint64_t generation, std::uint32_t code,
                                 std::span<const std::uint32_t, 5> args,
                                 ReEmotionServiceReplyV1 &reply) {
  if (!impl_->current || identity != impl_->active().cpu->context_id ||
      generation != impl_->active().cpu->lifecycle_generation)
    return REEMOTION_HLE_HOST_FAILURE;
  return impl_->service(args, code, reply);
}
EeThreadStats EeThreads::stats() const { return impl_->statistics; }
bool EeThreads::has_syscall_override(std::uint32_t selector) const noexcept {
  return impl_->helpers.has(selector);
}
std::uint32_t EeThreads::dispatch_interrupts(ReEmotionEeContextV1 &cpu) {
  return impl_->deliver(cpu);
}
bool EeThreads::in_interrupt() const noexcept {
  return impl_->interrupt_active;
}
std::uint32_t EeThreads::callback_return_pc() const noexcept {
  return impl_->callback_return;
}
} // namespace reemotion::runtime
