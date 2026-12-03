#include <stdint.h>
extern void serial_puts(const char *);
extern void serial_hex32(const uint32_t *);
extern uint32_t EndOfHeap(void);
extern uint32_t GetMemorySize(void);
extern void SetupHeap(void *, int32_t);
extern void FlushCache(int32_t);
extern void GetOsdConfigParam(uint32_t *);
extern void SetOsdConfigParam(const uint32_t *);
extern int AddIntcHandler2(int, int (*)(int, void *, void *), int, void *);
extern int RemoveIntcHandler(int, int);
extern int EnableIntc(int);
extern int DisableIntc(int);
extern int iEnableIntc(int);
extern int iDisableIntc(int);
extern int AddDmacHandler2(int, int (*)(int, void *, void *), int, void *);
extern int RemoveDmacHandler(int, int);
extern int EnableDmac(int);
extern int DisableDmac(int);
extern int iEnableDmac(int);
extern int iDisableDmac(int);
extern int SifSetReg(uint32_t, uint32_t);
extern uint32_t SifGetReg(uint32_t);
extern void SifStopDma(void);
extern void SifSetDChain(void);
extern void iSifSetDChain(void);
extern int SetSyscall(uint32_t, uint32_t);
extern int Copy(void *, const void *, int);
extern uint32_t GetEntryAddress(int);
extern void CopyWords(void);
extern char _end;
extern int CreateSema(const uint32_t *);
extern int DeleteSema(int);
extern int PollSema(int);
extern int CreateThread(const uint32_t *);
extern int StartThread(int, void *);
extern int DeleteThread(int);
extern int ChangeThreadPriority(int, int);
static volatile uint32_t child_value;
static uint8_t child_stack[1024] __attribute__((aligned(16)));
static void startup_child(void *value) {
  child_value = (uint32_t)(uintptr_t)value;
}
extern void StartupSetT2(void *, uint32_t);
static uint32_t status(void) {
  uint32_t value;
  __asm__ volatile("mfc0 %0, $12" : "=r"(value));
  return value;
}
static void set_status(uint32_t value) {
  __asm__ volatile("mtc0 %0, $12\n\tsync.p" : : "r"(value) : "memory");
}

/* Use the installed CRT0's bootstrap, while isolating the later SDK kernel
 * patches, timer setup and libc drivers from this service contract fixture. */
void _InitSys(void) {}
void _libcglue_init(void) {}
void _libcglue_deinit(void) {}
void _libcglue_args_parse(int argc, char **argv) {
  (void)argc;
  (void)argv;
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
static int handler(int cause, void *argument, void *address) {
  (void)cause;
  (void)argument;
  (void)address;
  return 0;
}
int main(int argc, char **argv) {
  uint32_t sp;
  __asm__ volatile("move %0, $sp" : "=r"(sp));
  const uint32_t top = 0x02000000 - 0x1000;
  const uint32_t base = top - 0x20000;
  int errors = check("stack", sp >= base && sp < top, 1);
  errors += check("argc", (uint32_t)argc, 0);
  errors += check("argv terminator", (uint32_t)(uintptr_t)argv[0], 0);
  errors += check("heap automatic", EndOfHeap(), base);
  errors += check("RAM bytes", GetMemorySize(), 0x02000000);
  SetupHeap(&_end, 0x1000);
  errors +=
      check("heap explicit", EndOfHeap() - (uint32_t)(uintptr_t)&_end, 0x1000);
  for (int mode = 0; mode < 4; ++mode)
    FlushCache(mode);
  SetupHeap(&_end, -1);
  errors += check("heap restored", EndOfHeap(), base);
  // Like SDK InitThread, use metadata-filled query fields and a priority0
  // child.
  const uint32_t sema_parameters[] = {0xdeadbeef, 2,          1,
                                      0x12345678, 0x76543210, 0x89abcdef};
  const int sema = CreateSema(sema_parameters);
  errors += check("SDK semaphore create", sema, 1);
  errors += check("SDK semaphore initial", PollSema(sema), sema);
  errors += check("SDK semaphore empty", PollSema(sema), (uint32_t)-1);
  errors += check("SDK semaphore delete", DeleteSema(sema), sema);
  uint32_t gp;
  __asm__ volatile("move %0, $gp" : "=r"(gp));
  const uint32_t thread_parameters[] = {0xdeadbeef,
                                        (uint32_t)(uintptr_t)startup_child,
                                        (uint32_t)(uintptr_t)child_stack,
                                        sizeof(child_stack),
                                        gp,
                                        0,
                                        0xdeadbeef,
                                        0x12345678,
                                        0x87654321};
  const int child = CreateThread(thread_parameters);
  errors += check("SDK priority0 create", child, 2);
  errors +=
      check("SDK priority0 start", StartThread(child, (void *)0x13579), child);
  // Root and child initially tie at0. Lowering root priority lets the FIFO
  // scheduler run the child to its natural ExitThread trampoline.
  errors += check("SDK root priority", ChangeThreadPriority(0, 1), 0);
  errors += check("SDK child result", child_value, 0x13579);
  errors += check("SDK child delete", DeleteThread(child), child);
  errors += check("SDK priority0 restore", ChangeThreadPriority(0, 0), 1);
  uint32_t original, actual;
  GetOsdConfigParam(&original);
  errors += check("OSD default", original, 0x00012010);
  // Match the SDK's kernel-version probe, then restore the full settings word.
  uint32_t probe = (original & ~0xe000u) | 0x2000u;
  SetOsdConfigParam(&probe);
  GetOsdConfigParam(&actual);
  errors += check("OSD probe", actual, probe);
  uint32_t changed = 0xffe2201d;
  SetOsdConfigParam(&changed);
  GetOsdConfigParam(&actual);
  errors += check("OSD changed", actual, changed);
  SetOsdConfigParam(&original);
  GetOsdConfigParam(&actual);
  errors += check("OSD restored", actual, original);
  // Registration/mask evidence only: this fixture does not deliver callbacks.
  const int first = AddIntcHandler2(11, handler, 0, (void *)0x1234);
  const int second = AddIntcHandler2(11, handler, -1, (void *)0x5678);
  errors += check("INTC first", first, 1);
  errors += check("INTC second", second, 2);
  errors += check("INTC enable", EnableIntc(11), 1);
  errors += check("INTC enabled", iEnableIntc(11), 0);
  errors += check("INTC mask", *(volatile uint32_t *)0x1000f010, 0x800);
  errors += check("INTC disable", iDisableIntc(11), 1);
  errors += check("INTC disabled", DisableIntc(11), 0);
  errors += check("INTC remove first", RemoveIntcHandler(11, first), 1);
  errors += check("INTC remove second", RemoveIntcHandler(11, second), 0);
  const int dma_first = AddDmacHandler2(5, handler, 0, (void *)0x1234);
  const int dma_second = AddDmacHandler2(5, handler, -1, (void *)0x5678);
  errors += check("DMAC first", dma_first, 1);
  errors += check("DMAC second", dma_second, 2);
  errors += check("DMAC invalid", AddDmacHandler2(10, handler, 0, 0), -1);
  errors += check("DMAC enable", EnableDmac(5), 1);
  errors += check("DMAC enabled", iEnableDmac(5), 0);
  errors += check("DMAC mask", *(volatile uint32_t *)0x1000e010, 0x00200000);
  errors += check("DMAC disable", iDisableDmac(5), 1);
  errors += check("DMAC disabled", DisableDmac(5), 0);
  errors += check("DMAC mask cleared", *(volatile uint32_t *)0x1000e010, 0);
  errors += check("DMAC wrong remove", RemoveDmacHandler(6, dma_first), -1);
  errors += check("DMAC remove first", RemoveDmacHandler(5, dma_first), 1);
  errors += check("DMAC remove second", RemoveDmacHandler(5, dma_second), 0);
  // No IOP has booted in this fixture. Software RPCINIT is merely stored
  // SDK state and must never manufacture the physical CMDINIT/BOOTEND flags.
  errors += check("SIF peer flags", SifGetReg(4), 0);
  errors += check("SIF local address set", SifSetReg(1, 0x12345670), 0);
  errors += check("SIF local address", SifGetReg(1), 0x12345670);
  errors +=
      check("SIF local MMIO", *(volatile uint32_t *)0x1000f200, 0x12345670);
  *(volatile uint32_t *)0x1000f200 = 0x80002000;
  errors += check("SIF local MMIO write", SifGetReg(1), 0x80002000);
  SifSetReg(3, 0x10000);
  SifSetReg(3, 0x20000);
  errors += check("SIF local flags", SifGetReg(3), 0x30000);
  SifSetReg(4, 0x70000);
  errors += check("SIF absent peer", SifGetReg(4), 0);
  errors += check("SIF SYSREG sub initial", SifGetReg(0x80000000), 0);
  errors += check("SIF SYSREG sub set", SifSetReg(0x80000000, 0x87654321), 0);
  errors += check("SIF SYSREG sub", SifGetReg(0x80000000), 0x87654321);
  SifSetReg(0x80000001, 0x13579bdf);
  errors += check("SIF SYSREG main", SifGetReg(0x80000001), 0x13579bdf);
  errors += check("SIF SYSREG RPC initial", SifGetReg(0x80000002), 0);
  SifSetReg(0x80000002, 1);
  errors += check("SIF SYSREG RPC", SifGetReg(0x80000002), 1);
  errors += check("SIF SYSREG no peer boot", SifGetReg(4), 0);
  // Arming the receive chain cannot complete it without actual peer data.
  SifSetDChain();
  errors += check("SIF receive armed", *(volatile uint32_t *)0x1000c000, 0x184);
  errors += check("SIF receive waiting", *(volatile uint32_t *)0x1000e010, 0);
  iSifSetDChain();
  errors +=
      check("SIF interrupt rearm", *(volatile uint32_t *)0x1000c000, 0x184);
  SifStopDma();
  errors +=
      check("SIF receive stopped", *(volatile uint32_t *)0x1000c000, 0x84);
  errors +=
      check("SIF stop no completion", *(volatile uint32_t *)0x1000e010, 0);
  SifStopDma();
  errors += check("SIF stop repeated", *(volatile uint32_t *)0x1000c000, 0x84);
  SifSetDChain();
  errors +=
      check("SIF receive restarted", *(volatile uint32_t *)0x1000c000, 0x184);
  errors += check("SIF receive no boot", SifGetReg(4), 0);
  // Mirror SDK helper upload and lookup, without substituting a host resolver.
  static const uint32_t lookup[] = {0x03e00008, 0x2402002a};
  errors += check("kernel Copy install",
                  SetSyscall(0x5a, (uint32_t)(uintptr_t)CopyWords), 0);
  errors += check("kernel Copy", Copy((void *)0x80075000, lookup, 8), 0);
  errors +=
      check("kernel copied word", *(volatile uint32_t *)0x80075000, 0x03e00008);
  errors += check("kernel lookup install", SetSyscall(0x5b, 0x80075000), 0);
  errors += check("kernel lookup", GetEntryAddress(0x55), 42);
  errors += check("kernel lookup clear", SetSyscall(0x5b, 0), 0);
  // The SDK SetT2 sequence temporarily enters kernel mode for KSEG1 MMIO,
  // then explicitly returns to user mode. CU0/EDI must remain usable there.
  const uint32_t before = status();
  errors += check("HLE COP0 controls", before & 0x10020c19, 0x10020c01);
  StartupSetT2((void *)0xb0001000, 1234);
  errors += check("SetT2 user mode", status() & 0x18, 0x10);
  set_status(status() & ~0x18u);
  errors += check("kernel timer read", *(volatile uint32_t *)0xb0001000, 1234);
  set_status(status() | 0x10u);
  __asm__ volatile("di\n\tsync.p" : : : "memory");
  errors += check("user DI", (status() >> 16) & 1, 0);
  __asm__ volatile("ei\n\tsync.p" : : : "memory");
  errors += check("user EI", (status() >> 16) & 1, 1);
  set_status(before);
  return errors;
}
