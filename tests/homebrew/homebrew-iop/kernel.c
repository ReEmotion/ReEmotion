#include <loadcore.h>
#include <stdio.h>
#include <sysclib.h>
#include <thbase.h>
#include <thevent.h>

// Exercise imported functions rather than GCC's explicit builtin aliases.
#undef strncpy
#undef memcmp
#undef strncmp
#undef index
#undef rindex
#undef strcmp
#undef memset

IRX_ID("reemotion_kernel", 1, 1);

extern int AddDrv(void *);
extern int DelDrv(const char *);
extern int test_open(const char *, int);
extern int test_close(int);
extern int test_read(int, void *, int);
extern int test_write(int, const void *, int);
extern int test_lseek(int, int, int);
extern int RegisterVblankHandler(int, int, int (*)(void *), void *);
extern int ReleaseVblankHandler(int, int (*)(void *));
extern int AllocHardTimer(int, int, int);
extern void SetTimerMode(int, unsigned);
extern unsigned GetTimerStatus(int);
extern void SetTimerCompare(int, unsigned);
extern int GetHardTimerIntrCode(int);
extern int RegisterIntrHandler(int, int, int (*)(void *), void *);
extern int EnableIntr(int);
extern int sceSifSetDma(void *, int);
extern int sceSifDmaStat(int);
extern int sceSetSliceDMA(unsigned, void *, unsigned, unsigned, int);
extern void sceStartDMA(unsigned);
extern int Kprintf(const char *, ...);
extern int CpuSuspendIntr(int *);
extern int CpuResumeIntr(int);
static int timer_id;
static int handoff_event;
static void handoff_child(void *unused) {
  (void)unused;
  SetEventFlag(handoff_event, 1);
  volatile unsigned *trace = (void *)0x6100;
  *trace = *trace * 16 + 1;
  ExitThread();
}
static int handoff_probe(void) {
  volatile unsigned *trace = (void *)0x6100;
  *trace = trace[1] = 0;
  iop_thread_info_t status;
  if (ReferThreadStatus(0, &status) < 0)
    return 1;
  iop_event_t event = {0, 0, 0};
  handoff_event = CreateEventFlag(&event);
  iop_thread_t thread = {TH_C, 0, handoff_child, 2048, status.currentPriority};
  int child = CreateThread(&thread);
  if (handoff_event < 0 || child < 0 || StartThread(child, 0) < 0)
    return 1;
  if (WaitEventFlag(handoff_event, 1, WEF_AND, 0) < 0)
    return 1;
  *trace = *trace * 16 + 2;
  trace[1] = *trace;
  // Waking an equal-priority parent does not preempt the running child.
  int failed = *trace != 0x12;
  if (!failed)
    failed += DeleteThread(child) != 0;
  failed += DeleteEventFlag(handoff_event) != 0;
  return failed;
}
static void deadline_child(void *unused) {
  (void)unused;
  DelayThread(10);
  *(volatile unsigned *)0x6110 = 0xddd10001;
  ExitThread();
}
static int deadline_probe(void) {
  volatile unsigned *trace = (void *)0x6110;
  trace[0] = trace[1] = 0;
  iop_thread_info_t status;
  if (ReferThreadStatus(0, &status) < 0)
    return 1;
  iop_thread_t thread = {TH_C, 0, deadline_child, 2048,
                         status.currentPriority - 1};
  int child = CreateThread(&thread);
  if (child < 0 || StartThread(child, 0) < 0)
    return 1;
  // A higher-priority child sleeps while this ready parent keeps executing.
  // Native admission must stop at the wake deadline, rather than completing
  // the parent's loop before reconsidering the delayed thread.
  while (!trace[0])
    ++trace[1];
  return trace[0] != 0xddd10001 || !trace[1] || DeleteThread(child) != 0;
}
static unsigned alarm_handler(void *argument) {
  volatile unsigned *words = argument;
  ++words[0];
  words[1] = 0x55667788;
  return words[0] < 2 ? 100 : 0;
}
static unsigned self_cancel_alarm(void *argument) {
  ++*(volatile unsigned *)argument;
  CancelAlarm(self_cancel_alarm, argument);
  return 100; // Cancellation must prevent this return from rearming it.
}
static int dma_handler(void *argument) {
  volatile unsigned *words = argument;
  ++words[0];
  words[1] = 0x11223344;
  return 1;
}
static int timer_handler(void *argument) {
  volatile unsigned *words = argument;
  words[1] = GetTimerStatus(timer_id);
  ++words[0];
  return 1;
}
static int vblank_one(void *argument) {
  volatile unsigned *words = argument;
  words[0] = words[0] * 16 + 1;
  words[1] = 0x12345678;
  return 1;
}
static int vblank_two(void *argument) {
  volatile unsigned *words = argument;
  words[0] = words[0] * 16 + 2;
  return 1;
}
static int init_calls, deinit_calls, init_failure;
static int driver_init(void *device) {
  ++init_calls;
  return device && !init_failure ? 0 : -7;
}
static int driver_deinit(void *device) {
  ++deinit_calls;
  return device ? 0 : -1;
}
static int file_open(unsigned *f, const char *name, int flags) {
  if (!strcmp(name, "fail"))
    return -7;
  return strcmp(name, "data") || flags != 3 || f[0] != 3 || f[1] != 3 || !f[2]
             ? -8
             : 0;
}
static int file_close(unsigned *f) { return f[2] ? 0 : -9; }
static int file_read(unsigned *f, unsigned char *data, int size) {
  const unsigned char literal[4] = {0x78, 0x56, 0x34, 0x12};
  int count = 0;
  while (count < size && f[3] < 4)
    data[count++] = literal[f[3]++];
  return count;
}
static int file_write(unsigned *f, const unsigned char *data, int size) {
  return size == 4 && data[0] == 0x78 && data[3] == 0x12 && f[2] ? 4 : -10;
}
static int file_seek(unsigned *f, int offset, int mode) {
  if (mode || offset < 0 || offset > 4)
    return -11;
  f[3] = offset;
  return offset;
}
static void *operations[17] = {
    (void *)driver_init, (void *)driver_deinit, 0,
    (void *)file_open,   (void *)file_close,    (void *)file_read,
    (void *)file_write,  (void *)file_seek};
static struct {
  const char *name;
  unsigned type, version;
  const char *description;
  void **operations;
} device = {"retest", 0x10, 1, "driver callback test", operations};

int _start(int argc, char **argv) {
  for (int i = 0; i < argc; ++i)
    if (!strcmp(argv[i], "handoff"))
      return handoff_probe();
  for (int i = 0; i < argc; ++i)
    if (!strcmp(argv[i], "deadline-probe"))
      return deadline_probe();
  for (int i = 0; i < argc; ++i)
    if (!strcmp(argv[i], "clock-probe")) {
      iop_sys_clock_t clock;
      int result = GetSystemTime(&clock);
      *(volatile unsigned *)0x6200 = clock.lo;
      *(volatile unsigned *)0x6204 = clock.hi;
      return result;
    }
  int failed = 0;
  memset((void *)0x6000, 0, 48);
  timer_id = AllocHardTimer(1, 16, 1);
  failed += timer_id != 3;
  failed += GetHardTimerIntrCode(timer_id) != 6;
  failed += RegisterIntrHandler(6, 1, timer_handler, (void *)0x6020) != 0;
  failed += EnableIntr(6) != 0;
  SetTimerCompare(timer_id, 60000);
  SetTimerMode(timer_id, 0x58);
  failed += RegisterVblankHandler(0, 64, vblank_one, (void *)0x6000) != 0;
  failed += RegisterVblankHandler(0, 64, vblank_one, (void *)0x6000) >= 0;
  failed += ReleaseVblankHandler(0, vblank_one) != 0;
  failed += ReleaseVblankHandler(0, vblank_one) >= 0;
  failed += RegisterVblankHandler(0, 64, vblank_one, (void *)0x6000) != 0;
  failed += RegisterVblankHandler(0, 32, vblank_two, (void *)0x6000) != 0;
  failed += RegisterVblankHandler(1, 64, vblank_one, (void *)0x6010) != 0;
  failed += DelDrv("retest") != -1;
  init_failure = 1;
  failed += AddDrv(&device) != -1;
  failed += init_calls != 1 || deinit_calls != 0;
  failed += DelDrv("retest") != -1;
  init_failure = 0;
  failed += AddDrv(&device) != 0;
  failed += init_calls != 2;
  failed += AddDrv(&device) != -1 || init_calls != 2;
  failed += test_open("retest3:fail", 3) != -7;
  int fd = test_open("retest3:data", 3);
  failed += fd != 3;
  failed += DelDrv("retest") != -1;
  unsigned word = 0;
  failed += test_read(fd, &word, 4) != 4 || word != 0x12345678;
  failed += test_read(fd, &word, 4) != 0;
  failed += test_lseek(fd, 1, 0) != 1;
  word = 0;
  failed += test_read(fd, &word, 4) != 3 || word != 0x00123456;
  word = 0x12345678;
  failed += test_write(fd, &word, 4) != 4;
  failed += test_close(fd) != 0;
  failed += test_close(fd) != -1;
  failed += DelDrv("retest") != 0;
  failed += deinit_calls != 1;
  failed += DelDrv("retest") != -1;
  char output[8] = {'?', '?', '?', '?', '?', '?', '?', '?'};
  const char source[] = {'a', 'b', 'c'}; // strncpy need not find a terminator.
  const char text[] = "abca";
  failed += strncpy(output + 1, source, 3) != output + 1;
  failed += output[0] != '?' || output[1] != 'a' || output[3] != 'c' ||
            output[4] != '?';
  strncpy(output + 1, "x", 4);
  failed += output[1] != 'x' || output[2] || output[3] || output[4] ||
            output[5] != '?';
  failed += memcmp("a\0z", "a\0y", 3) <= 0;
  failed += strncmp("a\0z", "a\0y", 3) != 0;
  failed += index(text, 'b') != text + 1;
  failed += rindex(text, 'a') != text + 3;
  failed += index(text, 0) != text + 4;
  iop_thread_info_t info;
  memset(&info, 0x55, sizeof(info));
  failed += ReferThreadStatus(0, &info) != 0;
  failed += info.status != THS_RUN || info.currentPriority != 32 ||
            info.initPriority != 32 || info.entry != (void *)_start ||
            info.waitType || info.wakeupCount || info.reserved[3];
  // Real DMAC MMIO, sound-RAM wrap and both HLE DMA subinterrupts. The worker
  // never borrows these guest stack buffers; completion follows actual copies.
  memset((void *)0x6040, 0, 32);
  failed += RegisterIntrHandler(36, 1, dma_handler, (void *)0x6040) != 0;
  failed += RegisterIntrHandler(40, 1, dma_handler, (void *)0x6050) != 0;
  failed += EnableIntr(36) != 0 || EnableIntr(40) != 0;
  *(volatile unsigned *)0xbf8010f0 |= 8 << 16;
  *(volatile unsigned *)0xbf801570 |= 8;
  *(volatile unsigned short *)0xbf90019a = 0xc020;
  *(volatile unsigned short *)0xbf9001a8 = 15;
  *(volatile unsigned short *)0xbf9001aa = 0xffff;
  unsigned samples[4] = {0x12345678, 0x9abcdef0, 0x11223344, 0x55667788};
  *(volatile unsigned *)0xbf8010c0 = (unsigned)samples;
  *(volatile unsigned short *)0xbf8010c4 = 2;
  *(volatile unsigned short *)0xbf8010c6 = 2;
  *(volatile unsigned *)0xbf8010c8 = 0x01000201;
  while (!*(volatile unsigned *)0x6040) {
  }
  failed += *(volatile unsigned *)0xbf8010c8 != 0x201;
  *(volatile unsigned short *)0xbf90059a = 0xc030;
  *(volatile unsigned short *)0xbf9005a8 = 15;
  *(volatile unsigned short *)0xbf9005aa = 0xffff;
  unsigned received[4] = {0, 0, 0, 0};
  *(volatile unsigned *)0xbf801500 = (unsigned)received;
  *(volatile unsigned *)0xbf801504 = 0x00020002;
  *(volatile unsigned *)0xbf801508 = 0x01000200;
  while (!*(volatile unsigned *)0x6050) {
  }
  failed += received[0] != 0x12345678 || received[1] != 0x9abcdef0 ||
            received[2] != 0x11223344 || received[3] != 0x55667788;
  iop_sys_clock_t converted;
  USec2SysClock(1, &converted);
  failed += converted.lo != 36 || converted.hi != 0;
  USec2SysClock(0xffffffff, &converted);
  failed += converted.lo != 0xdd2f1a7a || converted.hi != 0x24;
  u32 seconds, fraction;
  SysClock2USec(&converted, &seconds, &fraction);
  failed += seconds != 4294 || fraction != 967294;
  *(volatile unsigned *)0x6070 = converted.lo;
  *(volatile unsigned *)0x6074 = converted.hi;
  *(volatile unsigned *)0x6078 = seconds;
  *(volatile unsigned *)0x607c = fraction;
  memset((void *)0x60a0, 0, 32);
  converted.lo = 100;
  converted.hi = 0;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x60a0) != 0;
  while (*(volatile unsigned *)0x60a0 < 2) {
  }
  failed += CancelAlarm(alarm_handler, (void *)0x60a0) != -105;
  *(volatile unsigned *)0x60a0 = 0;
  converted.lo = 1000;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x60a0) != 0;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x60b0) != 0;
  failed += CancelAlarm(alarm_handler, (void *)0x60b0) != 0;
  while (*(volatile unsigned *)0x60a0 < 2) {
  }
  converted.lo = 1000;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x60b0) != 0;
  failed += CancelAlarm(alarm_handler, (void *)0x60b0) != 0;
  failed += CancelAlarm(alarm_handler, (void *)0x60b0) != -105;
  int old_interrupts;
  failed += CpuSuspendIntr(&old_interrupts) != 0;
  converted.lo = 0;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x60b0) != 0;
  failed += CancelAlarm(alarm_handler, (void *)0x60b0) != 0;
  failed += CpuResumeIntr(old_interrupts) != 0;
  *(volatile unsigned *)0x60c0 = 0;
  converted.lo = 100;
  failed += SetAlarm(&converted, self_cancel_alarm, (void *)0x60c0) != 0;
  while (!*(volatile unsigned *)0x60c0) {
  }
  converted.lo = 1000000;
  for (unsigned i = 0; i < 64; ++i)
    failed +=
        SetAlarm(&converted, alarm_handler, (void *)(0x6100 + i * 4)) != 0;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x6200) != -1;
  for (unsigned i = 0; i < 64; ++i)
    failed += CancelAlarm(alarm_handler, (void *)(0x6100 + i * 4)) != 0;
  converted.lo = 2000000;
  failed += SetAlarm(&converted, alarm_handler, (void *)0x60d0) != 0;
  // Exercise the SDK's O32 fifth direction argument and prepare/start split.
  // These same imports are used by the original memory-card SIO2 path.
  memset((void *)0x6080, 0, 32);
  failed += RegisterIntrHandler(44, 1, dma_handler, (void *)0x6080) != 0;
  failed += RegisterIntrHandler(45, 1, dma_handler, (void *)0x6090) != 0;
  failed += EnableIntr(44) != 0 || EnableIntr(45) != 0;
  *(volatile unsigned *)0xbf801570 |= (8 << 16) | (8 << 20);
  *(volatile unsigned *)0xbf808268 = 12;
  *(volatile unsigned *)0xbf808200 = (9 << 8) | (9 << 18);
  *(volatile unsigned *)0xbf808204 = 0;
  unsigned sio_input[32], sio_output[32];
  memset(sio_input, 0, sizeof(sio_input));
  memset(sio_output, 0x55, sizeof(sio_output));
  sio_input[0] = 0x4201;
  failed += sceSetSliceDMA(11, sio_input, 32, 1, 1) != 1;
  failed += sceSetSliceDMA(12, sio_output, 32, 1, 0) != 1;
  failed += *(volatile unsigned *)0xbf801548 != 0x201;
  failed += *(volatile unsigned *)0xbf801558 != 0x40000200;
  failed += *(volatile unsigned *)0x6080 || *(volatile unsigned *)0x6090;
  failed += sceSetSliceDMA(12, sio_output, 32, 1, 1) != 0;
  failed += *(volatile unsigned *)0xbf801558 != 0x40000200;
  *(volatile unsigned *)0xbf808268 = 1;
  sceStartDMA(12); // RX remains busy until the actual TX produces responses.
  sceStartDMA(11);
  while (!*(volatile unsigned *)0x6080 || !*(volatile unsigned *)0x6090) {
  }
  failed += sio_output[0] != 0xffffffff || sio_output[1] != 0xffffffff ||
            sio_output[2] != 0x555555ff || sio_output[31] != 0x55555555;
  failed += *(volatile unsigned *)0xbf801548 != 0x201;
  failed += *(volatile unsigned *)0xbf801558 != 0x40000200;
  unsigned sif_data[4] = {0x44332211, 0x88776655, 0xccbbaa99, 0x10ffeedd};
  unsigned sif_descriptor[4] = {(unsigned)sif_data, 0x7000, 16, 0};
  int sif_id = sceSifSetDma(sif_descriptor, 1);
  failed += sif_id <= 0 || sceSifDmaStat(0) != -1;
  *(volatile unsigned *)0x6060 = sif_id;
  *(volatile unsigned *)0x6064 = sceSifDmaStat(sif_id);
  // The later CPU store must not change the already accepted DMA snapshot.
  sif_data[0] = 0xaaaaaaaa;
  lc_internals_t *internals = GetLoadcoreInternalData();
  failed += !internals || internals->module_count != 2;
  ModuleInfo_t *module = internals->image_info;
  int found = 0;
  for (int n = 0; module && n < 2; ++n, module = module->next)
    if (!strcmp(module->name, "reemotion_kernel"))
      found = module->entry == (unsigned)_start && module->id != 0;
  failed += !found;
  iop_library_t descriptor = {0, 0, 0x101, 0, "remmath"};
  unsigned *functions = QueryLibraryEntryTable(&descriptor);
  failed += !functions || !functions[4];
  failed += QueryBootMode(3) != 0;
  *(volatile unsigned *)0xbf808268 = 0x3bc;
  failed += *(volatile unsigned *)0xbf808268 != 0x3bc;
  const int count =
      printf("kernel %08x %d %s %u %c %%", 0x12, -7, "ok", 42, 'Z');
  failed += count != sizeof("kernel 00000012 -7 ok 42 Z %") - 1;
  failed += Kprintf("sysmem %08x %d %s %u %c %%", 0x12, -7, "ok", 42, 'Z') !=
            sizeof("sysmem 00000012 -7 ok 42 Z %") - 1;
  failed += handoff_probe();
  return failed;
}
