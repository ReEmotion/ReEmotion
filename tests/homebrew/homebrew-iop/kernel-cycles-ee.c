#define NEWLIB_PORT_AWARE
#include "kernel-cycles.h"
#include <kernel.h>
#include <loadfile.h>
#include <sifrpc.h>
#include <stdint.h>
extern void serial_puts(const char *);
extern void serial_hex32(const uint32_t *);
/* Preserve original BIOS syscall handlers: no SDK alarm/thread/ExecPS2/TLB
 * patches. */
void _InitSys(void) {}
struct KernelCyclePacket kernel_cycles_ee __attribute__((aligned(64)));
struct KernelCyclePacket kernel_cycles_iop __attribute__((aligned(64)));
volatile unsigned kernel_cycles_done;
unsigned kernel_cycles_transport[4];
static SifRpcClientData_t client __attribute__((aligned(64)));
static unsigned request[4] __attribute__((aligned(64)));
static int sema;
static ee_sema_t create_descriptor;
static ee_thread_status_t thread_status;
static unsigned osd[8];
static void hex(unsigned value) {
  uint32_t word = value;
  serial_hex32(&word);
}
static unsigned minimum(const struct KernelCycleRow *r) {
  unsigned m = ~0u;
  for (unsigned i = 0; i < KC_SAMPLES; ++i)
    if (r->ticks[i] < m)
      m = r->ticks[i];
  return m;
}
static void measure(unsigned id, unsigned size, unsigned flags, void *function,
                    unsigned a, unsigned b, unsigned c) {
  struct KernelCycleRow *row = &kernel_cycles_ee.data[kernel_cycles_ee.rows++];
  row->id = id;
  row->size = size;
  row->flags = flags;
  row->target = (unsigned)function;
  struct KernelCycleCall call = {9, (unsigned)function, {a, b, c, 0}, 0, 0};
  for (unsigned n = 0; n < KC_SAMPLES; ++n) {
    EIntr();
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
      call.args[0] = CreateSema(&create_descriptor);
      if ((int)call.args[0] < 0) {
        kernel_cycles_ee.checks |= 0x400;
        return;
      }
    }
    if (flags & KC_INTERRUPTS_OFF)
      DIntr();
    kernel_cycle_call(&call);
    row->ticks[n] = call.ticks;
    row->results[n] = call.result;
    if (id == KC_SEMA_CREATE) {
      if ((int)call.result < 0)
        kernel_cycles_ee.checks |= 0x400;
      else
        DeleteSema(call.result);
    }
  }
}
static void report(const char *cpu, const struct KernelCyclePacket *p) {
  serial_puts("KCY ");
  serial_puts(cpu);
  serial_puts(" rows=");
  hex(p->rows);
  serial_puts(" checks=");
  hex(p->checks);
  serial_puts(" counter=");
  hex(p->counter);
  serial_puts("\r\n");
  const unsigned base = p->rows ? minimum(&p->data[0]) : 0;
  for (unsigned i = 0; i < p->rows && i < KC_ROWS; ++i) {
    const struct KernelCycleRow *r = &p->data[i];
    unsigned max = 0;
    for (unsigned n = 0; n < KC_SAMPLES; ++n)
      if (r->ticks[n] > max)
        max = r->ticks[n];
    serial_puts("KCY ");
    serial_puts(cpu);
    serial_puts(" id=");
    hex(r->id);
    serial_puts(" size=");
    hex(r->size);
    serial_puts(" flags=");
    hex(r->flags);
    serial_puts(" target=");
    hex(r->target);
    serial_puts(" min=");
    hex(minimum(r));
    serial_puts(" max=");
    hex(max);
    serial_puts(" minus_empty=");
    hex(minimum(r) - base);
    serial_puts(" result0=");
    hex(r->results[0]);
    serial_puts("\r\n");
  }
}
__attribute__((noinline)) void kernel_cycles_complete(void) {
  __asm__ volatile("" ::: "memory");
}
int kernel_cycle_probe_ee(void) {
  struct KernelCyclePacket *p = &kernel_cycles_ee;
  p->magic = KC_MAGIC;
  p->version = 1;
  p->cpu = 1;
  p->samples = KC_SAMPLES;
  p->counter = 9;
  p->mode = 0;
  p->rows = p->checks = 0;
  create_descriptor.init_count = 0;
  create_descriptor.max_count = 1;
  sema = CreateSema(&create_descriptor);
  int thread = GetThreadId();
  if (sema < 0 || thread < 0) {
    p->checks = 0x400;
    goto done;
  }
  int prior = DIntr();
  measure(KC_BASE, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_empty, 0, 0,
          0);
  measure(KC_NOP16, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_nop16, 0, 0,
          0);
  measure(KC_NOP64, 0, KC_LOCAL | KC_INTERRUPTS_OFF, kernel_cycle_nop64, 0, 0,
          0);
  if (minimum(&p->data[1]) <= minimum(&p->data[0]) ||
      minimum(&p->data[2]) <= minimum(&p->data[1]))
    p->checks |= 1;
  measure(KC_BASE_ON, 0, KC_LOCAL, kernel_cycle_empty, 0, 0, 0);
  measure(KC_THREAD, 0, KC_INTERRUPTS_OFF, GetThreadId, 0, 0, 0);
  measure(KC_MEMORY_SIZE, 0, KC_INTERRUPTS_OFF, GetMemorySize, 0, 0, 0);
  measure(KC_HEAP_END, 0, KC_INTERRUPTS_OFF, EndOfHeap, 0, 0, 0);
  measure(KC_OSD, 0, KC_INTERRUPTS_OFF, GetOsdConfigParam, (unsigned)osd, 0, 0);
  measure(KC_THREAD_STATUS, 0, KC_INTERRUPTS_OFF, ReferThreadStatus, thread,
          (unsigned)&thread_status, 0);
  measure(KC_WAIT_READY, 0, KC_AVAILABLE, WaitSema, sema, 0, 0);
  measure(KC_POLL_READY, 0, KC_AVAILABLE, PollSema, sema, 0, 0);
  measure(KC_POLL_EMPTY, 0, KC_UNAVAILABLE, PollSema, sema, 0, 0);
  measure(KC_SIGNAL, 0, KC_AVAILABLE, SignalSema, sema, 0, 0);
  measure(KC_SIGNAL_FULL, 0, KC_UNAVAILABLE, SignalSema, sema, 0, 0);
  measure(KC_SEMA_CREATE, 0, 0, CreateSema, (unsigned)&create_descriptor, 0, 0);
  measure(KC_SEMA_DELETE, 0, 0, DeleteSema, 0, 0, 0);
  if (prior)
    EIntr();
  else
    DIntr();
  DeleteSema(sema);
  sceSifInitRpc(0);
  int modres = -1;
  int module = SifLoadStartModule("host:server.irx", 0, 0, &modres);
  kernel_cycles_transport[0] = module;
  kernel_cycles_transport[1] = modres;
  if (module < 0 || modres) {
    p->checks |= 0x800;
    goto done;
  }
  for (unsigned n = 0; n < 128 && !client.server; ++n) {
    kernel_cycles_transport[2] = n + 1;
    int bind = sceSifBindRpc(&client, 0x52454d4f, 0);
    kernel_cycles_transport[3] = bind;
    if (bind < 0) {
      p->checks |= 0x1000;
      goto done;
    }
  }
  if (!client.server) {
    p->checks |= 0x2000;
    goto done;
  }
  kernel_cycles_transport[3] =
      sceSifCallRpc(&client, KC_RPC, 0, request, 4, &kernel_cycles_iop,
                    sizeof(kernel_cycles_iop), 0, 0);
  if ((int)kernel_cycles_transport[3] < 0)
    p->checks |= 0x2000;
done:
  serial_puts("KCY transport");
  for (unsigned n = 0; n < 4; ++n) {
    serial_puts(" ");
    hex(kernel_cycles_transport[n]);
  }
  serial_puts("\r\n");
  report("EE", p);
  report("IOP", &kernel_cycles_iop);
  unsigned failed = p->checks || kernel_cycles_iop.checks ||
                    kernel_cycles_iop.magic != KC_MAGIC ||
                    !kernel_cycles_iop.rows;
  serial_puts(failed ? "KCY suite FAIL\r\n" : "KCY suite PASS\r\n");
  FlushCache(0);
  kernel_cycles_done = failed ? 2 : 1;
  kernel_cycles_complete();
  KExit(failed);
  return failed;
}
