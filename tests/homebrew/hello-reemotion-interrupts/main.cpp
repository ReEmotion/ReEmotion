#include <cstdint>
extern "C" {
int add_intc(int, int (*)(int, void *, void *), int, void *);
int add_dmac(int, int (*)(int, void *, void *), int, void *);
int enable_intc(int);
int enable_dmac(int);
int wait_callbacks(volatile std::uint32_t *);
int slot_handler(int, void *, void *);
extern char wait_callbacks_begin[], wait_callbacks_end[];
void serial_puts(const char *);
void serial_hex32(const std::uint32_t *);
}
namespace {
volatile std::uint32_t done, order, first, second, skipped, dma_calls,
    dma_value, cause_bits, arguments, gp_ok, timer_pc, dma_pc, same_pc;
alignas(16) std::uint32_t output[4];
volatile std::uint32_t slot_value;
volatile std::uint32_t hsync_done, hsync_calls, hsync_count, hsync_arguments,
    hsync_gp, hsync_pc;
unsigned failures;
std::uint32_t gp() {
  std::uint32_t value;
  asm volatile("or %0, $gp, $zero" : "=r"(value));
  return value;
}
std::uint32_t expected_gp;
bool interrupted_in_wait(std::uint32_t pc) {
  return !(pc & 3) &&
         pc >= reinterpret_cast<std::uint32_t>(wait_callbacks_begin) &&
         pc < reinterpret_cast<std::uint32_t>(wait_callbacks_end);
}
int timer_first(int cause, void *argument, void *address) {
  timer_pc = reinterpret_cast<std::uint32_t>(address);
  ++first;
  order = order * 10 + 1;
  cause_bits = cause_bits | (cause == 9 ? 1 : 0);
  arguments =
      arguments | (argument == reinterpret_cast<void *>(0x1122) ? 1 : 0);
  gp_ok = gp_ok | (gp() == expected_gp ? 1 : 0);
  *reinterpret_cast<volatile std::uint32_t *>(0x10000010) = 0x400;
  asm volatile("sync\nei");
  return 0;
}
int timer_stop(int, void *, void *address) {
  same_pc = reinterpret_cast<std::uint32_t>(address) == timer_pc;
  ++second;
  order = order * 10 + 2;
  done = 1;
  asm volatile("sync\nei");
  return -1;
}
int timer_skipped(int, void *, void *) {
  ++skipped;
  return 0;
}
int dma_handler(int cause, void *argument, void *address) {
  dma_pc = reinterpret_cast<std::uint32_t>(address);
  ++dma_calls;
  dma_value = output[0];
  order = order * 10 + 8;
  cause_bits = cause_bits | (cause == 8 ? 2 : 0);
  arguments =
      arguments | (argument == reinterpret_cast<void *>(0x3344) ? 2 : 0);
  gp_ok = gp_ok | (gp() == expected_gp ? 2 : 0);
  // Clobber caller-saved registers: the interrupted guest values must survive.
  asm volatile("addiu $t0, $zero, -1\naddiu $t1, $zero, -2\nsync\nei" ::
                   : "t0", "t1");
  return 0;
}
int hsync_handler(int cause, void *argument, void *address) {
  ++hsync_calls;
  hsync_count = *reinterpret_cast<volatile std::uint32_t *>(0x10001800);
  hsync_arguments = cause == 12 && argument == reinterpret_cast<void *>(0x5566);
  hsync_gp = gp() == expected_gp;
  hsync_pc = interrupted_in_wait(reinterpret_cast<std::uint32_t>(address));
  // Stop counting and clear EQUF; INTC acknowledgment alone does not rearm it.
  *reinterpret_cast<volatile std::uint32_t *>(0x10001810) = 0x403;
  asm volatile("sync");
  hsync_done = 1;
  return 0;
}
void check(const char *name, std::uint32_t actual, std::uint32_t expected) {
  serial_puts(name);
  serial_puts(" actual=");
  serial_hex32(&actual);
  serial_puts(" expected=");
  serial_hex32(&expected);
  serial_puts(actual == expected ? " PASS\n" : " FAIL\n");
  failures += actual != expected;
}
} // namespace
extern "C" int serial_main() {
  asm volatile("di");
  expected_gp = gp();
  check("irq.intc.first.registered",
        add_intc(9, timer_first, -1, reinterpret_cast<void *>(0x1122)) > 0, 1);
  check("irq.intc.stop.registered", add_intc(9, timer_stop, -1, nullptr) > 0,
        1);
  check("irq.intc.skipped.registered",
        add_intc(9, timer_skipped, -1, nullptr) > 0, 1);
  check("irq.dmac.registered",
        add_dmac(8, dma_handler, -1, reinterpret_cast<void *>(0x3344)) > 0, 1);
  enable_intc(9);
  check("irq.slot.registered",
        add_dmac(8, slot_handler, -1,
                 const_cast<std::uint32_t *>(&slot_value)) > 0,
        1);
  enable_dmac(8);
  *reinterpret_cast<volatile std::uint32_t *>(0x70000000) = 0x89abcdef;
  *reinterpret_cast<volatile std::uint32_t *>(0x1000d010) =
      reinterpret_cast<std::uint32_t>(output);
  *reinterpret_cast<volatile std::uint32_t *>(0x1000d020) = 1;
  *reinterpret_cast<volatile std::uint32_t *>(0x1000d080) = 0;
  *reinterpret_cast<volatile std::uint32_t *>(0x1000d000) = 0x100;
  *reinterpret_cast<volatile std::uint32_t *>(0x10000000) = 0;
  *reinterpret_cast<volatile std::uint32_t *>(0x10000020) = 16;
  *reinterpret_cast<volatile std::uint32_t *>(0x10000010) = 0x180;
  check("irq.registers.preserved", wait_callbacks(&done), 0);
  check("irq.intc.first.calls", first, 1);
  check("irq.intc.stop.calls", second, 1);
  check("irq.intc.skipped.calls", skipped, 0);
  check("irq.dmac.calls", dma_calls, 1);
  check("irq.order", order, 812);
  check("irq.dmac.data.visible", dma_value, 0x89abcdef);
  check("irq.return.slot", slot_value, 8);
  check("irq.causes", cause_bits, 3);
  check("irq.arguments", arguments, 3);
  check("irq.gp", gp_ok, 3);
  check("irq.intc.interrupted.pc", interrupted_in_wait(timer_pc), 1);
  check("irq.dmac.interrupted.pc", interrupted_in_wait(dma_pc), 1);
  check("irq.chain.same.pc", same_pc, 1);
  check("irq.intc.ack",
        *reinterpret_cast<volatile std::uint32_t *>(0x1000f000) & 0x200, 0);
  check("irq.dmac.ack",
        *reinterpret_cast<volatile std::uint32_t *>(0x1000e010) & 0x100, 0);
  asm volatile("di");
  check("irq.hsync.registered",
        add_intc(12, hsync_handler, -1, reinterpret_cast<void *>(0x5566)) > 0,
        1);
  enable_intc(12);
  *reinterpret_cast<volatile std::uint32_t *>(0x10001800) = 0;
  *reinterpret_cast<volatile std::uint32_t *>(0x10001820) = 3;
  *reinterpret_cast<volatile std::uint32_t *>(0x10001810) = 0x183;
  check("irq.hsync.registers.preserved", wait_callbacks(&hsync_done), 0);
  check("irq.hsync.calls", hsync_calls, 1);
  check("irq.hsync.count", hsync_count, 3);
  check("irq.hsync.arguments", hsync_arguments, 1);
  check("irq.hsync.gp", hsync_gp, 1);
  check("irq.hsync.interrupted.pc", hsync_pc, 1);
  check("irq.hsync.ack",
        *reinterpret_cast<volatile std::uint32_t *>(0x1000f000) & 0x1000, 0);
  check("irq.failures", failures, 0);
  return failures;
}
