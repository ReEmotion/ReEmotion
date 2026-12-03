#ifndef REEMOTION_KERNEL_CYCLES_H
#define REEMOTION_KERNEL_CYCLES_H
/* Diagnostic wire data only; not a Runtime or guest execution ABI. */
#define KC_MAGIC 0x4b435931u
#define KC_SAMPLES 32u
#define KC_ROWS 32u
#define KC_RPC 90u
enum {
  KC_BASE = 0,
  KC_NOP16,
  KC_NOP64,
  KC_MULT4,
  KC_DIV4,
  KC_TIMER_READ = 6,
  KC_BASE_ON = 7,
  KC_THREAD = 8,
  KC_MEMORY_SIZE,
  KC_HEAP_END,
  KC_OSD,
  KC_THREAD_STATUS,
  KC_WAIT_READY = 16,
  KC_POLL_READY,
  KC_POLL_EMPTY,
  KC_SIGNAL,
  KC_SIGNAL_FULL,
  KC_SEMA_CREATE,
  KC_SEMA_DELETE,
  KC_SUSPEND_ON = 24,
  KC_SUSPEND_OFF,
  KC_RESUME_ON,
  KC_RESUME_OFF,
  KC_COPY = 32,
  KC_FILL = 48
};
enum {
  KC_INTERRUPTS_OFF = 1,
  KC_LOCAL = 2,
  KC_AVAILABLE = 4,
  KC_UNAVAILABLE = 8
};
struct KernelCycleCall {
  /* EE: COP0 register9; IOP: opaque TIMRMAN handle, never decoded as a pointer.
   */
  unsigned counter, function, args[4], result, ticks;
};
struct KernelCycleRow {
  unsigned id, size, flags, target;
  unsigned ticks[KC_SAMPLES], results[KC_SAMPLES];
};
struct KernelCyclePacket {
  unsigned magic, version, cpu, rows, samples, counter, mode, checks;
  struct KernelCycleRow data[KC_ROWS];
};
_Static_assert(sizeof(unsigned) == 4 &&
                   sizeof(struct KernelCyclePacket) == 8736,
               "Cycle diagnostic must have the same EE/IOP wire layout");
void kernel_cycle_call(struct KernelCycleCall *);
void kernel_cycle_empty(void);
void kernel_cycle_nop16(void);
void kernel_cycle_nop64(void);
void kernel_cycle_mult4(void);
void kernel_cycle_div4(void);
void *kernel_cycle_probe_iop(unsigned, void *, unsigned);
int kernel_cycle_probe_ee(void);
#endif
