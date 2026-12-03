#include <kernel.h>
#include <stdint.h>
#include <string.h>
#include <timer.h>
#include <timer_alarm.h>

extern void serial_puts(const char *);
extern void serial_hex32(const uint32_t *);
extern char _ftext[], _etext[];

/* Keep the real SDK CRT0 and _InitSys. Libc device installation belongs to
 * SIF/IOP, so this kernel startup fixture does not initialize libc drivers. */
void _libcglue_init(void) {}
void _libcglue_deinit(void) {}
static int parsed_argc;
static char **parsed_argv;
void _libcglue_args_parse(int argc, char **argv) {
  parsed_argc = argc;
  parsed_argv = argv;
}
static int same_string(const char *actual, const char *expected) {
  while (*actual && *actual == *expected) {
    ++actual;
    ++expected;
  }
  return *actual == *expected;
}
static int check(const char *name, uint32_t actual, uint32_t expected) {
  serial_puts(name);
  serial_puts(" actual=");
  serial_hex32(&actual);
  serial_puts(" expected=");
  serial_hex32(&expected);
  serial_puts(actual == expected ? " PASS\r\n" : " FAIL\r\n");
  return actual != expected;
}
static volatile uint32_t alarm_calls, alarm_id, cancelled_calls;
static volatile uint32_t alarm_argument = 1, alarm_schedule = 1, alarm_late = 1,
                         alarm_masked = 1, alarm_pc = 1, alarm_priority = 1;
static uint32_t alarm_cookie;
static volatile uint32_t idle_calls, idle_query = 1, idle_pc = 1,
                                     idle_priority = 1;
static volatile uint32_t idle_release, idle_release_result = 1;
static volatile uint32_t suspend_calls, suspend_query = 1, suspend_pc = 1,
                                        suspend_priority = 1;
static int idle_sema, idle_thread;
static unsigned char delete_stack[8192] __attribute__((aligned(16)));
static volatile uint32_t delete_argument, delete_after;
static volatile uint32_t terminate_after;
static volatile uint32_t release_result, release_local;
static volatile uint32_t kernel_alarm_calls, kernel_alarm_target;
static volatile uint32_t kernel_alarm_arguments = 1, kernel_alarm_mode = 1,
                         kernel_alarm_return = 1, kernel_alarm_gp = 1,
                         kernel_alarm_reschedule = 1, kernel_alarm_idle;
static uint32_t kernel_expected_gp;
static int kernel_sema;
static void kernel_alarm(s32 id, u16 time, void *common) {
  uint32_t status, gp;
  __asm__ volatile("mfc0 %0, $12" : "=r"(status));
  __asm__ volatile("move %0, $gp" : "=r"(gp));
  kernel_alarm_arguments &= id == 0 && common == &alarm_cookie;
  kernel_alarm_arguments &= time == (uint16_t)kernel_alarm_target;
  kernel_alarm_mode &= (status & 0x1001fu) == 0x10u;
  kernel_alarm_gp &= gp == kernel_expected_gp;
  kernel_alarm_return &= (uintptr_t)__builtin_return_address(0) == 0x8200c;
  ++kernel_alarm_calls;
  if (kernel_alarm_calls == 1) {
    kernel_alarm_reschedule &= iSetAlarm(8, kernel_alarm, common) == 0;
    kernel_alarm_target = *T3_COMP;
  } else if (kernel_alarm_calls == 3) {
    kernel_alarm_idle = GetThreadId() == 0;
    iSignalSema(kernel_sema);
  }
}
static int in_guest_text(void *address) {
  const uintptr_t pc = (uintptr_t)address;
  return !(pc & 3) && pc >= (uintptr_t)_ftext && pc < (uintptr_t)_etext;
}
static void release_worker(void *argument) {
  (void)argument;
  volatile uint32_t retained = 0xcafebabe;
  release_result = SleepThread();
  release_local = retained;
  ExitThread();
}
static void terminate_worker(void *argument) {
  (void)argument;
  SleepThread();
  ++terminate_after;
}
static void delete_worker(void *argument) {
  delete_argument = (uint32_t)(uintptr_t)argument;
  ExitDeleteThread();
  ++delete_after;
}
static uint64_t idle_alarm(s32 id, uint64_t scheduled, uint64_t actual,
                           void *argument, void *last_pc) {
  (void)id;
  (void)scheduled;
  (void)actual;
  /* The HLE idle owner has no running guest instruction. */
  idle_pc &= last_pc == NULL;
  ++idle_calls;
  ee_thread_status_t thread;
  ee_sema_t semaphore;
  idle_query &= iReferThreadStatus(idle_thread, &thread) == THS_WAIT;
  idle_query &= thread.waitType == (argument ? TSW_SLEEP : TSW_SEMA);
  idle_query &= thread.waitId == (argument ? 0u : (uint32_t)idle_sema);
  idle_query &= iReferSemaStatus(idle_sema, &semaphore) == idle_sema;
  idle_query &= semaphore.count == 0 && semaphore.wait_threads == !argument;
  /* An idle callback has no TH_SELF, but can update its blocked owner without
   * making the unfinished wait ready. */
  idle_priority &= iChangeThreadPriority(TH_SELF, 3) == -1;
  idle_priority &= iChangeThreadPriority(idle_thread, 3) == 1;
  idle_priority &= iReferThreadStatus(idle_thread, &thread) == THS_WAIT;
  idle_priority &= thread.current_priority == 3;
  idle_priority &= thread.waitType == (argument ? TSW_SLEEP : TSW_SEMA);
  idle_priority &= iChangeThreadPriority(idle_thread, 1) == 3;
  if (idle_release)
    idle_release_result &= iReleaseWaitThread(idle_thread) == idle_thread;
  else if (argument)
    iWakeupThread(idle_thread);
  else
    iSignalSema(idle_sema);
  return 0;
}
static uint64_t timer_alarm(s32 id, uint64_t scheduled, uint64_t actual,
                            void *argument, void *last_pc) {
  alarm_pc &= in_guest_text(last_pc);
  uint32_t status;
  __asm__ volatile("mfc0 %0, $12" : "=r"(status));
  alarm_id = (uint32_t)id;
  alarm_argument &= argument == &alarm_cookie;
  alarm_schedule &= scheduled == 0x4000u + alarm_calls * 0x8000u;
  alarm_late &= actual >= scheduled;
  alarm_masked &= !(status & 0x10001u);
  ee_thread_status_t thread;
  alarm_priority &= iChangeThreadPriority(TH_SELF, 3) == 1;
  alarm_priority &= iReferThreadStatus(TH_SELF, &thread) == THS_RUN;
  alarm_priority &= thread.current_priority == 3;
  alarm_priority &= iChangeThreadPriority(TH_SELF, 1) == 3;
  ++alarm_calls;
  return alarm_calls < 3 ? 0x8000 : 0;
}
static uint64_t suspend_alarm(s32 id, uint64_t scheduled, uint64_t actual,
                              void *argument, void *last_pc) {
  (void)id;
  (void)scheduled;
  (void)actual;
  (void)argument;
  ++suspend_calls;
  if (suspend_calls == 1) {
    suspend_pc &= in_guest_text(last_pc);
    // The SDK queues a request for its helper instead of suspending this
    // callback's owner directly. The helper runs after callback restoration.
    suspend_query &= _iGetThreadId() == idle_thread;
    suspend_query &= iSuspendThread(idle_thread) == 0;
    return 0x20000;
  }
  ee_thread_status_t thread;
  suspend_pc &= last_pc == NULL;
  suspend_query &= _iGetThreadId() == 0;
  suspend_query &= iReferThreadStatus(idle_thread, &thread) == THS_SUSPEND;
  suspend_query &= thread.waitType == 0;
  suspend_priority &= iChangeThreadPriority(idle_thread, 3) == 1;
  suspend_priority &= iReferThreadStatus(idle_thread, &thread) == THS_SUSPEND;
  suspend_priority &= thread.current_priority == 3;
  suspend_priority &= iChangeThreadPriority(idle_thread, 1) == 3;
  suspend_query &= iResumeThread(idle_thread) == idle_thread;
  return 0;
}
static uint64_t cancelled_alarm(s32 id, uint64_t scheduled, uint64_t actual,
                                void *argument, void *last_pc) {
  (void)id;
  (void)scheduled;
  (void)actual;
  (void)argument;
  (void)last_pc;
  ++cancelled_calls;
  return 0;
}
/* Exercise the real libkernel implementation, including PCPYH/PCPYLD/SQ.
 * Volatile bytes keep verification independent of libc or compiler builtins. */
static int check_sdk_memset(void) {
  static volatile unsigned char bytes[160] __attribute__((aligned(16)));
  static const uint32_t lengths[] = {0,  1,  7,  8,  15, 16, 17,
                                     31, 32, 33, 63, 64, 65, 95};
  uint32_t failures = 0, calls = 0;
  for (uint32_t offset = 0; offset != 16; ++offset)
    for (uint32_t j = 0; j != sizeof(lengths) / sizeof(lengths[0]); ++j)
      for (uint32_t fill = 0; fill != 3; ++fill) {
        const int value = fill == 0 ? 0 : fill == 1 ? 0x1a5 : -1;
        for (uint32_t k = 0; k != sizeof(bytes); ++k)
          bytes[k] = 0x3c;
        void *start = (void *)(bytes + 16 + offset);
        void *result = memset(start, value, lengths[j]);
        failures += result != start;
        for (uint32_t k = 0; k != sizeof(bytes); ++k) {
          const unsigned char expected =
              k >= 16 + offset && k < 16 + offset + lengths[j]
                  ? (unsigned char)value
                  : 0x3c;
          failures += bytes[k] != expected;
        }
        ++calls;
      }
  return check("SDK MMI memset calls", calls, 672) +
         check("SDK MMI memset failures", failures, 0);
}
int main(int argc, char **argv) {
  int errors = check("SDK main entered", 1, 1);
  errors += check_sdk_memset();
  errors += check("SDK argc", argc, argc ? 4 : 0);
  errors += check("SDK argv", argv[0] != NULL, argc != 0);
  int argument_bytes = argc == 0;
  if (argc == 4) {
    argument_bytes = same_string(argv[0], "ReEmotion") &&
                     same_string(argv[1], "two words") &&
                     same_string(argv[2], "") &&
                     same_string(argv[3], "--log-level");
    /* Arguments are writable guest storage, not borrowed host strings. */
    char saved = argv[1][0];
    argv[1][0] = 'T';
    argument_bytes &= same_string(argv[1], "Two words");
    argv[1][0] = saved;
  }
  errors += check("SDK argument bytes", argument_bytes, 1);
  errors += check("SDK argv terminator",
                  argc >= 0 && argc < 16 && argv[argc] == NULL, 1);
  errors += check("SDK libc argument forwarding",
                  parsed_argc == argc && parsed_argv == argv, 1);
  errors += check("SDK root id", GetThreadId(), 1);
  /* InitThread lowers the root to priority1 after the priority0 SDK helper
   * starts and blocks on its semaphore. */
  errors += check("SDK root priority", ChangeThreadPriority(0, 1), 1);
  ee_thread_status_t root, helper;
  ee_sema_t helper_sema;
  errors += check("SDK root query", ReferThreadStatus(TH_SELF, &root), THS_RUN);
  errors += check("SDK root query priority", root.current_priority, 1);
  errors += check("SDK helper query", ReferThreadStatus(2, &helper), THS_WAIT);
  errors += check("SDK helper wait", helper.waitType, TSW_SEMA);
  errors += check(
      "SDK helper semaphore",
      ReferSemaStatus(helper.waitId, &helper_sema) == (int)helper.waitId, 1);
  errors += check("SDK helper waiters", helper_sema.wait_threads, 1);
  errors += check("SDK RAM", GetMemorySize(), 0x02000000);
  uint32_t status;
  __asm__ volatile("mfc0 %0, $12" : "=r"(status));
  errors += check("SDK interrupts enabled", (status >> 16) & 1, 1);
  /* Use the actual SDK wrappers. Stopping reception never boots an IOP or
   * acknowledges a DMA completion, and it must not disturb Timer2 delivery. */
  sceSifSetDChain();
  errors +=
      check("SDK SIF receive armed", *(volatile uint32_t *)0x1000c000, 0x184);
  sceSifStopDma();
  errors += check("SDK SIF receive stopped",
                  *(volatile uint32_t *)0x1000c000 & 0x100, 0);
  errors += check("SDK SIF stop no peer", sceSifGetReg(4), 0);
  sceSifStopDma();
  sceSifSetDChain();
  errors += check("SDK SIF receive restarted", *(volatile uint32_t *)0x1000c000,
                  0x184);
  sceSifStopDma();
  /* This strong reference pulls the SDK's optional timer initializer into
   * _InitSys. Observe virtual counter progress, never host elapsed time. */
  const uint64_t before = GetTimerSystemTime();
  errors += check("SDK timer enabled", (*T2_MODE >> 7) & 1, 1);
  for (volatile uint32_t i = 0; i < 512; ++i) {
  }
  const uint64_t after = GetTimerSystemTime();
  errors += check("SDK timer progress", after > before, 1);
  /* Exercise the real SDK handler across multiple wraps. BUSCLK keeps the
   * workload bounded; iGetTimerSystemTime alone can compensate for only one
   * unacknowledged overflow, so it cannot satisfy this check without delivery.
   * Keep the SDK's interrupt enables and acknowledge existing MODE flags. */
  *T2_MODE = (*T2_MODE & ~3u) | 0xc00u;
  *T2_COUNT = 0;
  const uint64_t wrap_start = GetTimerSystemTime();
  uint64_t wrap_end = wrap_start;
  unsigned polls = 0;
  unsigned monotonic = 1;
  while (wrap_end - wrap_start < 0x20000 && polls++ < 16384) {
    const uint64_t next = GetTimerSystemTime();
    if (next < wrap_end) {
      monotonic = 0;
      break;
    }
    wrap_end = next;
  }
  errors += check("SDK timer wraps", wrap_end - wrap_start >= 0x20000, 1);
  errors += check("SDK timer monotonic", monotonic, 1);
  const int32_t id = SetTimerAlarm(0x4000, timer_alarm, &alarm_cookie);
  errors += check("SDK alarm allocated", id > 0, 1);
  const uint64_t alarm_start = GetTimerSystemTime();
  polls = 0;
  while (alarm_calls < 3 && GetTimerSystemTime() - alarm_start < 0x40000 &&
         polls++ < 32768) {
  }
  errors += check("SDK alarm calls", alarm_calls, 3);
  errors += check("SDK alarm id", alarm_id == (uint32_t)id, 1);
  errors += check("SDK alarm argument", alarm_argument, 1);
  errors += check("SDK alarm schedule", alarm_schedule, 1);
  errors += check("SDK alarm actual time", alarm_late, 1);
  errors += check("SDK alarm interrupt mask", alarm_masked, 1);
  errors += check("SDK alarm interrupted PC", alarm_pc, 1);
  errors += check("SDK alarm priority", alarm_priority, 1);
  const int32_t cancelled = SetTimerAlarm(0x10000, cancelled_alarm, NULL);
  errors += check("SDK cancel allocated", cancelled > 0, 1);
  errors += check("SDK alarm cancel", ReleaseTimerAlarm(cancelled), 0);
  const uint64_t cancel_start = GetTimerSystemTime();
  polls = 0;
  while (GetTimerSystemTime() - cancel_start < 0x20000 && polls++ < 16384) {
  }
  errors += check("SDK cancel elapsed",
                  GetTimerSystemTime() - cancel_start >= 0x20000, 1);
  errors += check("SDK cancelled calls", cancelled_calls, 0);
  /* The SDK helper is already blocked. These waits leave no ready EE thread;
   * the timer must advance without executing a fabricated guest busy loop. */
  ee_sema_t semaphore = {0};
  semaphore.max_count = 1;
  idle_sema = CreateSema(&semaphore);
  errors += check("SDK idle semaphore", idle_sema > 0, 1);
  idle_thread = GetThreadId();
  volatile uint32_t retained = 0x13579bdf;
  errors += check("SDK idle signal alarm",
                  SetTimerAlarm(0x20000, idle_alarm, NULL) > 0, 1);
  errors +=
      check("SDK idle semaphore wake", WaitSema(idle_sema) == idle_sema, 1);
  errors += check("SDK idle signal calls", idle_calls, 1);
  errors += check("SDK idle wake alarm",
                  SetTimerAlarm(0x20000, idle_alarm, &alarm_cookie) > 0, 1);
  errors += check("SDK idle thread wake", SleepThread(), idle_thread);
  errors += check("SDK idle wake calls", idle_calls, 2);
  idle_release = 1;
  errors += check("SDK release sema alarm",
                  SetTimerAlarm(0x20000, idle_alarm, NULL) > 0, 1);
  errors += check("SDK release sema wait", WaitSema(idle_sema), UINT32_MAX);
  errors += check("SDK release sleep alarm",
                  SetTimerAlarm(0x20000, idle_alarm, &alarm_cookie) > 0, 1);
  errors += check("SDK release sleep wait", SleepThread(), UINT32_MAX);
  errors += check("SDK release idle calls", idle_calls, 4);
  errors += check("SDK release interrupt result", idle_release_result, 1);
  idle_release = 0;
  errors += check("SDK idle status queries", idle_query, 1);
  errors += check("SDK idle priority", idle_priority, 1);
  errors += check("SDK idle interrupted PC", idle_pc, 1);
  errors += check("SDK retained stack", retained, 0x13579bdf);
  errors +=
      check("SDK idle semaphore delete", DeleteSema(idle_sema) == idle_sema, 1);
  errors += check("SDK suspend alarm",
                  SetTimerAlarm(0x20000, suspend_alarm, NULL) > 0, 1);
  const uint64_t suspend_start = GetTimerSystemTime();
  polls = 0;
  while (suspend_calls < 2 && GetTimerSystemTime() - suspend_start < 0x80000 &&
         polls++ < 32768) {
  }
  errors += check("SDK suspend calls", suspend_calls, 2);
  errors += check("SDK suspend helper and idle", suspend_query, 1);
  errors += check("SDK suspend priority", suspend_priority, 1);
  errors += check("SDK suspend interrupted PC", suspend_pc, 1);
  errors += check("SDK suspend retained stack", retained, 0x13579bdf);
  errors += check("SDK suspend resumed", ReferThreadStatus(0, NULL), THS_RUN);
  /* The actual SDK wrapper must end this native invocation before the kernel
   * can delete its record. A higher-priority child finishes before Start
   * returns. */
  ee_thread_t definition = {0};
  definition.func = (void *)delete_worker;
  definition.stack = delete_stack;
  definition.stack_size = sizeof(delete_stack);
  definition.gp_reg = &_gp;
  definition.initial_priority = 0;
  const int deleted = CreateThread(&definition);
  errors += check("SDK delete allocated", deleted > 0, 1);
  errors += check("SDK delete started",
                  StartThread(deleted, (void *)0x2468ace0) == deleted, 1);
  errors += check("SDK delete absent", ReferThreadStatus(deleted, NULL), 0);
  errors += check("SDK delete argument", delete_argument, 0x2468ace0);
  errors += check("SDK delete no resume", delete_after, 0);
  errors += check("SDK delete missing", DeleteThread(deleted) < 0, 1);
  definition.func = (void *)terminate_worker;
  const int victim = CreateThread(&definition);
  errors += check("SDK terminate allocated", victim > 0, 1);
  errors +=
      check("SDK terminate started", StartThread(victim, NULL) == victim, 1);
  errors += check("SDK terminate result", TerminateThread(victim) == victim, 1);
  errors += check("SDK terminate dormant", ReferThreadStatus(victim, NULL),
                  THS_DORMANT);
  errors += check("SDK terminate no resume", terminate_after, 0);
  errors += check("SDK terminate deleted", DeleteThread(victim) == victim, 1);
  definition.func = (void *)release_worker;
  const int released = CreateThread(&definition);
  errors += check("SDK release allocated", released > 0, 1);
  errors +=
      check("SDK release started", StartThread(released, NULL) == released, 1);
  errors +=
      check("SDK release result", ReleaseWaitThread(released) == released, 1);
  errors += check("SDK release wait result", release_result, UINT32_MAX);
  errors += check("SDK release local", release_local, 0xcafebabe);
  errors += check("SDK release dormant", ReferThreadStatus(released, NULL),
                  THS_DORMANT);
  errors += check("SDK release deleted", DeleteThread(released) == released, 1);
  /* First validate allocation/cancellation without delivering a callback. */
  const int interrupts = DIntr();
  const int first_alarm = SetAlarm(0x4000, kernel_alarm, &alarm_cookie);
  const int second_alarm = iSetAlarm(0x6000, kernel_alarm, &alarm_cookie);
  errors += check("SDK kernel alarm first", first_alarm, 0);
  errors += check("SDK kernel alarm second", second_alarm, 1);
  errors += check("SDK kernel alarm running", (*T3_MODE >> 8) & 1, 1);
  errors += check("SDK kernel alarm interrupt cancel",
                  iReleaseAlarm(second_alarm) >= 0, 1);
  errors += check("SDK kernel alarm cancel", ReleaseAlarm(first_alarm) >= 0, 1);
  errors +=
      check("SDK kernel alarm missing", ReleaseAlarm(first_alarm), UINT32_MAX);
  errors += check("SDK kernel alarm interrupt missing",
                  iReleaseAlarm(second_alarm), UINT32_MAX);
  errors += check("SDK kernel alarm stopped", (*T3_MODE >> 8) & 1, 0);
  errors += check("SDK kernel alarm not delivered", kernel_alarm_calls, 0);
  if (interrupts)
    EIntr();
  __asm__ volatile("move %0, $gp" : "=r"(kernel_expected_gp));
  DIntr();
  errors += check("SDK kernel dispatch allocated",
                  SetAlarm(8, kernel_alarm, &alarm_cookie), 0);
  kernel_alarm_target = *T3_COMP;
  EIntr();
  const uint64_t kernel_begin = GetTimerSystemTime();
  for (unsigned n = 0; n < 10000 && kernel_alarm_calls < 2 &&
                       GetTimerSystemTime() - kernel_begin < 0x100000;
       ++n) {
  }
  errors += check("SDK kernel dispatch calls", kernel_alarm_calls, 2);
  errors += check("SDK kernel dispatch reschedule", kernel_alarm_reschedule, 1);
  ee_sema_t kernel_definition = {0};
  kernel_definition.max_count = 1;
  kernel_sema = CreateSema(&kernel_definition);
  errors += check("SDK kernel idle semaphore", kernel_sema > 0, 1);
  DIntr();
  errors += check("SDK kernel idle allocated",
                  SetAlarm(8, kernel_alarm, &alarm_cookie), 0);
  kernel_alarm_target = *T3_COMP;
  EIntr();
  errors +=
      check("SDK kernel idle wake", WaitSema(kernel_sema) == kernel_sema, 1);
  errors += check("SDK kernel idle calls", kernel_alarm_calls, 3);
  errors += check("SDK kernel idle owner", kernel_alarm_idle, 1);
  errors += check("SDK kernel dispatch arguments", kernel_alarm_arguments, 1);
  errors += check("SDK kernel dispatch user mode", kernel_alarm_mode, 1);
  errors += check("SDK kernel dispatch return PC", kernel_alarm_return, 1);
  errors += check("SDK kernel dispatch GP", kernel_alarm_gp, 1);
  errors += check("SDK kernel dispatch stopped", (*T3_MODE >> 8) & 1, 0);
  errors += check("SDK kernel idle delete",
                  DeleteSema(kernel_sema) == kernel_sema, 1);
  serial_puts(errors ? "SDK startup FAIL\r\n" : "SDK startup PASS\r\n");
  /* Explicit process exit unwinds the SDK's blocked helper before unmapping.
   * This does not exercise TerminateLibrary's TLB-reset cleanup. */
  KExit(errors);
  return errors;
}
