#include <cstdint>

struct Thread {
  std::uint32_t status;
  void (*func)(void *);
  void *stack;
  std::int32_t stack_size;
  void *gp;
  std::int32_t initial_priority, current_priority;
  std::uint32_t attr, option;
};
struct Sema {
  std::int32_t count, max_count, init_count, wait_threads;
  std::uint32_t attr, option;
};
struct ThreadStatus {
  Thread thread;
  std::uint32_t wait_type, wait_id, wakeups;
};
static_assert(sizeof(Thread) == 36 && sizeof(Sema) == 24 &&
              sizeof(ThreadStatus) == 48);
extern "C" {
int CreateThread(const Thread *);
int DeleteThread(int);
int StartThread(int, void *);
void ExitThread();
void ExitDeleteThread();
int TerminateThread(int);
int ReleaseWaitThread(int);
int iReleaseWaitThread(int);
int SuspendThread(int);
int _iSuspendThread(int);
int ResumeThread(int);
int iResumeThread(int);
int ChangeThreadPriority(int, int);
int iChangeThreadPriority(int, int);
int RotateThreadReadyQueue(int);
int GetThreadId();
int ReferThreadStatus(int, ThreadStatus *);
int iReferThreadStatus(int, ThreadStatus *);
int SleepThread();
int WakeupThread(int);
int CancelWakeupThread(int);
int CreateSema(const Sema *);
int DeleteSema(int);
int SignalSema(int);
int WaitSema(int);
int PollSema(int);
int ReferSemaStatus(int, Sema *);
int iReferSemaStatus(int, Sema *);
void thread_sentinels(int, volatile std::uint32_t *);
void thread_clobber();
void serial_puts(const char *);
void serial_hex32(const volatile std::uint32_t *);
extern char _gp;
}
namespace {
alignas(16) char stack_a[8192], stack_b[8192];
volatile std::uint32_t trace[32], count, arguments, locals;
volatile std::uint32_t deleted_calls, deleted_after;
volatile std::uint32_t terminated_calls, terminated_after;
volatile std::uint32_t priority_calls;
volatile std::uint32_t released_calls, released_result, released_local,
    released_wakes;
alignas(16) volatile std::uint32_t saved[8];
int gate, done, termination_sema;
void record(unsigned value) {
  const auto at = count;
  trace[at] = value;
  count = at + 1;
}
__attribute__((noinline)) void nested_wait() {
  volatile std::uint32_t sentinel = 0x12345678;
  thread_sentinels(gate, saved);
  locals = sentinel;
}
void worker_a(void *argument) {
  arguments =
      static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(argument));
  if (arguments == 2) {
    record(11);
    ExitThread();
    return;
  }
  record(1);
  nested_wait();
  record(3);
  WaitSema(gate);
  record(7);
  SignalSema(done);
  ExitThread();
}
void worker_b(void *argument) {
  const auto mode = reinterpret_cast<std::uintptr_t>(argument);
  if (mode == 16) {
    priority_calls = priority_calls + 1;
    ExitThread();
    return;
  }
  if (mode >= 8 && mode <= 15) {
    volatile std::uint32_t retained = 0xcafebabe;
    released_result = mode & 1 ? WaitSema(termination_sema) : SleepThread();
    released_local = retained;
    if (mode & 1) {
      const int self = GetThreadId();
      released_wakes = SleepThread() == self;
      released_wakes = released_wakes + (SleepThread() == self);
    }
    released_calls = released_calls + 1;
    ExitThread();
    return;
  }
  if (mode >= 4 && mode <= 7) {
    terminated_calls = terminated_calls + 1;
    if (mode == 4)
      SleepThread();
    else if (mode == 5)
      WaitSema(termination_sema);
    else
      ChangeThreadPriority(GetThreadId(), 64);
    terminated_after = terminated_after + 1;
    ExitThread();
    return;
  }
  if (reinterpret_cast<std::uintptr_t>(argument) == 3) {
    deleted_calls = deleted_calls + 1;
    ExitDeleteThread();
    deleted_after = deleted_after + 1;
    return;
  }
  if (reinterpret_cast<std::uintptr_t>(argument) == 2) {
    SleepThread(); // Consume the wakeup posted before this thread ran.
    record(12);
    SleepThread();
    record(13);
    return;
  }
  record(2);
  thread_clobber();
  SignalSema(gate);
  RotateThreadReadyQueue(40);
  record(4);
  SleepThread();
  record(6);
  SignalSema(gate);
}
const Thread description_a{0,  worker_a, stack_a, sizeof(stack_a), &_gp,
                           40, 0,        0x1234,  0x5678};
__attribute__((noinline)) int create_delete_worker() {
  // Rebuild the descriptor after scheduling instead of loading code pointers
  // spilled before other threads could write guest memory.
  Thread description;
  volatile Thread &fields = description;
  fields.status = 0;
  fields.func = worker_b;
  fields.stack = stack_b;
  fields.stack_size = sizeof(stack_b);
  fields.gp = &_gp;
  fields.initial_priority = 40;
  fields.current_priority = 0;
  fields.attr = 0;
  fields.option = 0;
  return CreateThread(&description);
}
int check(const char *name, std::uint32_t actual, std::uint32_t expected) {
  serial_puts(name);
  serial_puts(" actual=0x");
  serial_hex32(&actual);
  serial_puts(" expected=0x");
  serial_hex32(&expected);
  serial_puts("\r\n");
  return actual != expected;
}
} // namespace
extern "C" int serial_main() {
  const int root = GetThreadId();
  ThreadStatus root_status{}, dormant{}, waiting{}, sleeping{}, ready{},
      ended{};
  Sema queued{}, available{};
  const int running_result = ReferThreadStatus(0, &root_status);
  ChangeThreadPriority(root, 64);
  const Sema parameters{0, 2, 0, 0, 0x9abc, 0xdef0};
  gate = CreateSema(&parameters);
  done = CreateSema(&parameters);
  const int a = CreateThread(&description_a);
  // A stack-built descriptor exercises analysis of guest field stores.
  const Thread description_b{0, worker_b, stack_b, sizeof(stack_b), &_gp, 40,
                             0, 0,        0};
  const int b = CreateThread(&description_b);
  const int dormant_result = ReferThreadStatus(a, &dormant);
  StartThread(a, reinterpret_cast<void *>(1));
  const int waiting_result = ReferThreadStatus(a, &waiting);
  const int queued_result = ReferSemaStatus(gate, &queued);
  StartThread(b, reinterpret_cast<void *>(1));
  const int sleeping_result = iReferThreadStatus(b, &sleeping);
  record(5);
  WakeupThread(b);
  WaitSema(done);
  record(8);
  StartThread(a, reinterpret_cast<void *>(2));
  ChangeThreadPriority(b, 64);
  StartThread(b, reinterpret_cast<void *>(2));
  WakeupThread(b);
  const int ready_result = ReferThreadStatus(b, &ready);
  RotateThreadReadyQueue(64);
  WakeupThread(b);
  RotateThreadReadyQueue(64);
  int failures = 0;
  constexpr unsigned expected[]{1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 13};
  failures += check("threads.count", count, 11);
  for (unsigned i = 0; i < 11; ++i)
    failures += check("threads.order", trace[i], expected[i]);
  failures += check("threads.argument", arguments, 2);
  failures += check("threads.local", locals, 0x12345678);
  constexpr std::uint32_t banks[]{0x11223344, 0x55667788, 0x99aabbcc,
                                  0xddeeff00, 0x10203040, 0x50607080,
                                  0x3fc00000, 0x00800000};
  for (unsigned i = 0; i < 8; ++i)
    failures += check("threads.register", saved[i], banks[i]);
  failures += check("threads.poll_empty", PollSema(gate) < 0, 1);
  failures += check("threads.cancel_wake", CancelWakeupThread(a), 0);
  const int ended_result = ReferThreadStatus(b, &ended);
  SignalSema(gate);
  const int available_result = iReferSemaStatus(gate, &available);
  failures += check("query.running", running_result, 1);
  failures += check("query.root_status", root_status.thread.status, 1);
  failures += check("query.root_stack", root_status.thread.stack_size, 16384);
  failures += check("query.dormant", dormant_result, 16);
  failures += check("query.function", dormant.thread.func == worker_a, 1);
  failures += check("query.stack", dormant.thread.stack == stack_a, 1);
  failures += check("query.stack_size", dormant.thread.stack_size, 8192);
  failures += check("query.gp", dormant.thread.gp == &_gp, 1);
  failures +=
      check("query.initial_priority", dormant.thread.initial_priority, 40);
  failures += check("query.attribute", dormant.thread.attr, 0x1234);
  failures += check("query.option", dormant.thread.option, 0x5678);
  failures += check("query.waiting", waiting_result, 4);
  failures += check("query.wait_type", waiting.wait_type, 2);
  failures += check("query.wait_id", waiting.wait_id == unsigned(gate), 1);
  failures += check("query.sema_id", queued_result == gate, 1);
  failures += check("query.sema_waiters", queued.wait_threads, 1);
  failures += check("query.sleeping", sleeping_result, 4);
  failures += check("query.sleep_type", sleeping.wait_type, 1);
  failures += check("query.ready", ready_result, 2);
  failures += check("query.ready_priority", ready.thread.current_priority, 64);
  failures += check("query.ready_initial", ready.thread.initial_priority, 40);
  failures += check("query.wakeups", ready.wakeups, 1);
  failures += check("query.ended", ended_result, 16);
  failures += check("query.ended_wait", ended.wait_type, 0);
  failures += check("query.status_only", ReferThreadStatus(0, nullptr), 1);
  failures += check("query.sema_interrupt", available_result == gate, 1);
  failures += check("query.sema_count", available.count, 1);
  failures += check("query.sema_max", available.max_count, 2);
  failures += check("query.sema_initial", available.init_count, 0);
  failures += check("query.sema_attribute", available.attr, 0x9abc);
  failures += check("query.sema_option", available.option, 0xdef0);
  DeleteThread(a);
  DeleteThread(b);
  DeleteSema(gate);
  DeleteSema(done);
  failures += check("query.deleted_thread", ReferThreadStatus(a, &dormant), 0);
  failures +=
      check("query.deleted_sema", ReferSemaStatus(gate, &queued) < 0, 1);
  const int first = create_delete_worker();
  const int first_started = StartThread(first, reinterpret_cast<void *>(3));
  failures += check("exit_delete.first_id", first == a, 1);
  failures += check("exit_delete.first_start", first_started == first, 1);
  failures +=
      check("exit_delete.first_absent", ReferThreadStatus(first, nullptr), 0);
  const int reused = create_delete_worker();
  const int reused_started = StartThread(reused, reinterpret_cast<void *>(3));
  failures += check("exit_delete.reused_id", reused == first, 1);
  failures += check("exit_delete.reused_start", reused_started == reused, 1);
  failures +=
      check("exit_delete.reused_absent", ReferThreadStatus(reused, nullptr), 0);
  failures += check("exit_delete.calls", deleted_calls, 2);
  failures += check("exit_delete.no_resume", deleted_after, 0);
  failures += check("exit_delete.delete_missing", DeleteThread(reused) < 0, 1);
  const Sema termination_parameters{0, 1, 0, 0, 0, 0};
  termination_sema = CreateSema(&termination_parameters);
  for (unsigned mode = 4; mode <= 7; ++mode) {
    const int victim = create_delete_worker();
    if (mode == 7)
      ChangeThreadPriority(root, 0);
    failures +=
        check("terminate.start",
              StartThread(victim, reinterpret_cast<void *>(mode)) == victim, 1);
    failures += check("terminate.result", TerminateThread(victim) == victim, 1);
    failures +=
        check("terminate.dormant", ReferThreadStatus(victim, nullptr), 16);
    failures += check("terminate.repeated", TerminateThread(victim) < 0, 1);
    failures += check("terminate.delete", DeleteThread(victim) == victim, 1);
    if (mode == 7)
      ChangeThreadPriority(root, 64);
  }
  failures += check("terminate.calls", terminated_calls, 3);
  failures += check("terminate.no_resume", terminated_after, 0);
  failures += check("terminate.signal",
                    SignalSema(termination_sema) == termination_sema, 1);
  failures += check("terminate.poll",
                    PollSema(termination_sema) == termination_sema, 1);
  for (unsigned mode = 8; mode <= 11; ++mode) {
    const int victim = create_delete_worker();
    const auto before = released_calls;
    failures +=
        check("release.start",
              StartThread(victim, reinterpret_cast<void *>(mode)) == victim, 1);
    if (mode & 1) {
      WakeupThread(victim);
      WakeupThread(victim);
    }
    failures += check("release.result",
                      (mode >= 10 ? iReleaseWaitThread(victim)
                                  : ReleaseWaitThread(victim)) == victim,
                      1);
    failures += check("release.scheduling", released_calls - before,
                      mode >= 10 ? 0 : 1);
    if (mode >= 10) {
      failures += check("release.ready", ReferThreadStatus(victim, nullptr), 2);
      ChangeThreadPriority(root, 64);
    }
    failures += check("release.wait_result", released_result, 0xffffffff);
    failures += check("release.local", released_local, 0xcafebabe);
    failures +=
        check("release.dormant", ReferThreadStatus(victim, nullptr), 16);
    failures += check("release.repeated", ReleaseWaitThread(victim) < 0, 1);
    failures += check("release.delete", DeleteThread(victim) == victim, 1);
  }
  failures += check("release.calls", released_calls, 4);
  failures += check("release.posted_wakes", released_wakes, 2);
  failures += check("release.signal",
                    SignalSema(termination_sema) == termination_sema, 1);
  failures +=
      check("release.poll", PollSema(termination_sema) == termination_sema, 1);
  for (unsigned mode = 12; mode <= 15; ++mode) {
    const int victim = create_delete_worker();
    const auto before = released_calls;
    failures +=
        check("suspend.start",
              StartThread(victim, reinterpret_cast<void *>(mode)) == victim, 1);
    failures += check(
        "suspend.result",
        (mode & 1 ? _iSuspendThread(victim) : SuspendThread(victim)) == victim,
        1);
    failures += check("suspend.wait", ReferThreadStatus(victim, nullptr), 12);
    failures += check("suspend.repeated", SuspendThread(victim) < 0, 1);
    if (mode & 1) {
      WakeupThread(victim);
      WakeupThread(victim);
    }
    if (mode >= 14)
      ReleaseWaitThread(victim);
    else if (mode & 1)
      SignalSema(termination_sema);
    else
      WakeupThread(victim);
    failures += check("suspend.no_execution", released_calls - before, 0);
    failures +=
        check("suspend.after_wake", ReferThreadStatus(victim, nullptr), 8);
    failures += check(
        "suspend.resume",
        (mode & 1 ? iResumeThread(victim) : ResumeThread(victim)) == victim, 1);
    failures +=
        check("suspend.scheduling", released_calls - before, mode & 1 ? 0 : 1);
    if (mode & 1)
      ChangeThreadPriority(root, 64);
    failures += check("suspend.wait_result", released_result,
                      mode >= 14 ? 0xffffffff
                      : mode & 1 ? termination_sema
                                 : victim);
    failures += check("suspend.local", released_local, 0xcafebabe);
    failures +=
        check("suspend.dormant", ReferThreadStatus(victim, nullptr), 16);
    failures += check("suspend.delete", DeleteThread(victim) == victim, 1);
  }
  failures += check("suspend.calls", released_calls - 4, 4);
  ChangeThreadPriority(root, 0);
  const int priority_worker = create_delete_worker();
  failures +=
      check("priority.start",
            StartThread(priority_worker, reinterpret_cast<void *>(16)) ==
                priority_worker,
            1);
  failures +=
      check("priority.old", iChangeThreadPriority(priority_worker, 0), 40);
  failures += check("priority.self", iChangeThreadPriority(0, 64), 0);
  // The child now outranks its caller. Interrupt services must still return
  // without a switch; a normal scheduling boundary selects it afterward.
  failures += check("priority.deferred", priority_calls, 0);
  failures +=
      check("priority.ready", ReferThreadStatus(priority_worker, nullptr), 2);
  RotateThreadReadyQueue(127);
  failures += check("priority.ran", priority_calls, 1);
  failures += check("priority.dormant",
                    ReferThreadStatus(priority_worker, nullptr), 16);
  failures += check("priority.delete",
                    DeleteThread(priority_worker) == priority_worker, 1);
  failures += check("terminate.sema_delete",
                    DeleteSema(termination_sema) == termination_sema, 1);
  serial_puts(failures ? "threads FAIL\r\n" : "threads PASS\r\n");
  return failures;
}
