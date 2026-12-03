/* Original BIOS exports, bracketed by counter reads; output occurs afterward.
 */
#include "kernel-cycles.h"
#include <intrman.h>
#include <sysclib.h>
#include <thbase.h>
#include <thsemap.h>
#include <timrman.h>
#undef memcpy
#undef memset

static struct KernelCyclePacket packet __attribute__((aligned(64)));
static unsigned char source[8192] __attribute__((aligned(16)));
static unsigned char destination[8192] __attribute__((aligned(16)));
static unsigned counter;
static int sema, saved_state;
static iop_sema_t create_descriptor;

static unsigned minimum(const struct KernelCycleRow *r) {
  unsigned m = ~0u;
  for (unsigned i = 0; i < KC_SAMPLES; ++i)
    if (r->ticks[i] < m)
      m = r->ticks[i];
  return m;
}
static void measure(unsigned id, unsigned size, unsigned flags, void *function,
                    unsigned a, unsigned b, unsigned c) {
  struct KernelCycleRow *row = &packet.data[packet.rows++];
  row->id = id;
  row->size = size;
  row->flags = flags;
  row->target = (unsigned)function;
  struct KernelCycleCall call = {
      counter, (unsigned)function, {a, b, c, 0}, 0, 0};
  for (unsigned n = 0; n < KC_SAMPLES; ++n) {
    /* Establish explicit states outside the timed assembly wrapper. All
     * hardware interrupt sources are masked, while syscall legality still
     * sees the intended global interrupt-enable state. */
    int scratch;
    CpuSuspendIntr(&scratch);
    if (id == KC_WAIT_READY || id == KC_POLL_READY) {
      PollSema(sema);
      SignalSema(sema);
    }
    if (id == KC_POLL_EMPTY || id == KC_SIGNAL)
      PollSema(sema);
    if (id == KC_SIGNAL_FULL) {
      while (PollSema(sema) >= 0) {
      }
      SignalSema(sema);
    }
    if (id == KC_SEMA_DELETE) {
      CpuResumeIntr(1);
      call.args[0] = CreateSema(&create_descriptor);
      CpuSuspendIntr(&scratch);
      if ((int)call.args[0] < 0) {
        packet.checks |= 0x400;
        return;
      }
    }
    CpuResumeIntr((flags & KC_INTERRUPTS_OFF) ? 0 : 1);
    kernel_cycle_call(&call);
    row->ticks[n] = call.ticks;
    row->results[n] = call.result;
    if (id == KC_SEMA_CREATE) {
      if ((int)call.result < 0)
        packet.checks |= 0x400;
      else
        DeleteSema(call.result);
    }
  }
  if (id >= KC_COPY && id < KC_FILL) {
    for (unsigned i = 0; i < size; ++i)
      if (destination[i] != source[i])
        packet.checks |= 0x100;
  } else if (id >= KC_FILL) {
    for (unsigned i = 0; i < size; ++i)
      if (destination[i] != 0x5a)
        packet.checks |= 0x100;
  }
}
void *kernel_cycle_probe_iop(unsigned method, void *data, unsigned bytes) {
  (void)method;
  (void)data;
  (void)bytes;
  packet.magic = KC_MAGIC;
  packet.version = 1;
  packet.cpu = 2;
  packet.rows = 0;
  packet.samples = KC_SAMPLES;
  packet.checks = 0;
  int timer = AllocHardTimer(1, 32, 1);
  counter = (unsigned)timer; // Opaque across different TIMRMAN revisions.
  packet.counter = counter;
  packet.mode = 0;
  if (timer <= 0) {
    packet.checks = 0x200;
    return &packet;
  }
  SetTimerMode(timer, 0);
  SetTimerCounter(timer, 0);
  create_descriptor.initial = 0;
  create_descriptor.max = 1;
  sema = CreateSema(&create_descriptor);
  if (sema < 0) {
    packet.checks = 0x400;
    FreeHardTimer(timer);
    return &packet;
  }
  for (unsigned i = 0; i < sizeof(source); ++i)
    source[i] = (unsigned char)(i ^ (i >> 8));
  int prior;
  CpuSuspendIntr(&prior);
  volatile unsigned *mask = (volatile unsigned *)0xbf801074;
  unsigned old_mask = *mask;
  *mask = 0;
  measure(KC_BASE, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_empty, 100, 7,
          0);
  measure(KC_NOP16, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_nop16, 100, 7,
          0);
  measure(KC_NOP64, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_nop64, 100, 7,
          0);
  measure(KC_MULT4, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_mult4, 100, 7,
          0);
  measure(KC_DIV4, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_div4, 100, 7,
          0);
  unsigned base = minimum(&packet.data[0]);
  if (minimum(&packet.data[1]) != base + 16)
    packet.checks |= 1;
  if (minimum(&packet.data[2]) != base + 64)
    packet.checks |= 2;
  if (minimum(&packet.data[3]) != base + 36)
    packet.checks |= 4;
  if (minimum(&packet.data[4]) != base + 168)
    packet.checks |= 8;
  measure(KC_TIMER_READ, 0, KC_INTERRUPTS_OFF, GetTimerCounter, counter, 0, 0);
  measure(KC_BASE_ON, 0, KC_LOCAL, kernel_cycle_empty, 100, 7, 0);
  measure(KC_THREAD, 0, KC_INTERRUPTS_OFF, GetThreadId, 0, 0, 0);
  measure(KC_SUSPEND_ON, 0, 0, CpuSuspendIntr, (unsigned)&saved_state, 0, 0);
  measure(KC_SUSPEND_OFF, 0, KC_INTERRUPTS_OFF, CpuSuspendIntr,
          (unsigned)&saved_state, 0, 0);
  measure(KC_RESUME_ON, 0, KC_INTERRUPTS_OFF, CpuResumeIntr, 1, 0, 0);
  measure(KC_RESUME_OFF, 0, KC_INTERRUPTS_OFF, CpuResumeIntr, 0, 0, 0);
  measure(KC_WAIT_READY, 0, KC_AVAILABLE, WaitSema, sema, 0, 0);
  measure(KC_POLL_READY, 0, KC_AVAILABLE, PollSema, sema, 0, 0);
  measure(KC_POLL_EMPTY, 0, KC_UNAVAILABLE, PollSema, sema, 0, 0);
  measure(KC_SIGNAL, 0, KC_AVAILABLE, SignalSema, sema, 0, 0);
  measure(KC_SIGNAL_FULL, 0, KC_UNAVAILABLE, SignalSema, sema, 0, 0);
  measure(KC_SEMA_CREATE, 0, 0, CreateSema, (unsigned)&create_descriptor, 0, 0);
  measure(KC_SEMA_DELETE, 0, 0, DeleteSema, 0, 0, 0);
  const unsigned lengths[] = {0, 16, 64, 256, 2048, 8192};
  for (unsigned i = 0; i < 6; ++i)
    measure(KC_COPY + i, lengths[i], KC_INTERRUPTS_OFF, memcpy,
            (unsigned)destination, (unsigned)source, lengths[i]);
  for (unsigned i = 0; i < 6; ++i)
    measure(KC_FILL + i, lengths[i], KC_INTERRUPTS_OFF, memset,
            (unsigned)destination, 0x5a, lengths[i]);
  int scratch;
  CpuSuspendIntr(&scratch);
  *mask = old_mask;
  CpuResumeIntr(prior);
  DeleteSema(sema);
  FreeHardTimer(timer);
  return &packet;
}
