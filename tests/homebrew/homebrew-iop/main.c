#define NEWLIB_PORT_AWARE
#include <fileio.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <kernel.h>
#include <loadfile.h>
#include <sifrpc.h>
#include <stdint.h>

extern void serial_puts(const char *);
extern void serial_hex32(const uint32_t *);
extern unsigned char iop_module_begin[], iop_module_end[];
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
static SifRpcClientData_t client __attribute__((aligned(64)));
static uint32_t request[4] __attribute__((aligned(64))) = {10};
static uint32_t reply[4] __attribute__((aligned(64)));
static unsigned char readback[64] __attribute__((aligned(64)));
static SifRpcClientData_t device __attribute__((aligned(64)));
static SifRpcReceiveData_t other_data __attribute__((aligned(64)));
static uint32_t upload[4] __attribute__((aligned(64))) = {
    0x12345678, 0x90abcdef, 0x76543210, 0xfedcba98};
int main(void) {
#ifdef REEMOTION_KERNEL_CYCLES
  extern int kernel_cycle_probe_ee(void);
  return kernel_cycle_probe_ee();
#endif
  int failed = 0, module_result = -1;
  serial_puts("IOP integration begin\r\n");
  sceSifInitRpc(0);
  const int module =
      SifExecModuleBuffer(iop_module_begin, iop_module_end - iop_module_begin,
                          0, NULL, &module_result);
  failed += check("IRX loaded", module > 0, 1);
  failed += check("IRX entry", module_result, 0);
  for (unsigned n = 0; n < 8 && !client.server; ++n)
    failed +=
        check("Custom RPC bind", sceSifBindRpc(&client, 0x52454d4f, 0), 0);
  failed += check("Custom RPC active", client.server != NULL, 1);
  if (client.server)
    for (unsigned n = 0; n < 2; ++n) {
      failed += check(
          "Custom RPC call",
          sceSifCallRpc(&client, 7 + n, 0, request, 4, reply, 4, NULL, NULL),
          0);
      failed += check("Custom RPC result", reply[0], 17 + n);
    }
  const int fd = fioOpen("host:integration.bin", 0x603);
  failed += check("File open", fd >= 3, 1);
  if (fd >= 3) {
    failed += check("File write", fioWrite(fd, "ReEmotion!", 10), 10);
    failed += check("File seek", fioLseek(fd, 0, 0), 0);
    failed += check("File read", fioRead(fd, readback + 1, 10), 10);
    failed += check("File first byte", readback[1], 'R');
    failed += check("File last byte", readback[10], '!');
    failed += check("File close", fioClose(fd), 0);
  }
  failed +=
      check("File traversal rejected", fioOpen("host:../escape", 1) < 0, 1);
  failed += check("Unavailable card", fioOpen("mc0:missing", 1) < 0, 1);
  failed += check("Missing RPC bind", sceSifBindRpc(&device, 0x1234ffff, 0), 0);
  failed += check("Missing RPC inactive", device.server == NULL, 1);
  failed +=
      check("CDVD control bind", sceSifBindRpc(&device, 0x80000593, 0), 0);
  failed += check("CDVD control active", device.server != NULL, 1);
  if (device.server) {
    failed += check(
        "CDVD no-disc call",
        sceSifCallRpc(&device, 3, 0, request, 4, reply, 4, NULL, NULL), 0);
    failed += check("CDVD no-disc result", reply[0], 0);
    failed +=
        check("RTC call",
              sceSifCallRpc(&device, 1, 0, NULL, 0, reply, 16, NULL, NULL), 0);
    failed += check("RTC available", reply[0], 1);
    const unsigned char *clock = (const unsigned char *)&reply[1];
    failed +=
        check("RTC valid BCD",
              clock[0] == 0 && (clock[1] & 15) <= 9 && clock[1] <= 0x59 &&
                  (clock[2] & 15) <= 9 && clock[2] <= 0x59 &&
                  (clock[3] & 15) <= 9 && clock[3] <= 0x23 && clock[5] >= 1 &&
                  clock[5] <= 0x31 && clock[6] >= 1 && clock[6] <= 0x12,
              1);
  }
  failed += check("Heap init", SifInitIopHeap(), 0);
  void *iop_buffer = SifAllocIopHeap(sizeof(upload));
  failed += check("Heap allocated", iop_buffer != NULL, 1);
  if (iop_buffer) {
    SifDmaTransfer_t transfer = {upload, iop_buffer, sizeof(upload), 0};
    FlushCache(0);
    int dma = sceSifSetDma(&transfer, 1);
    failed += check("Other-data upload", dma > 0, 1);
    while (sceSifDmaStat(dma) >= 0) {
    }
    readback[0] = readback[8] = 0x55;
    failed +=
        check("Other-data copy",
              sceSifGetOtherData(&other_data,
                                 (void *)((uintptr_t)iop_buffer | 0xffe00000u),
                                 readback + 1, 7, 0),
              0);
    failed += check("Other-data first", readback[1], 0x78);
    failed += check("Other-data last", readback[7], 0xab);
    failed += check("Other-data left guard", readback[0], 0x55);
    failed += check("Other-data right guard", readback[8], 0x55);
    failed += check("Heap freed", SifFreeIopHeap(iop_buffer), 0);
  }
  device.server = NULL;
  failed +=
      check("Power control bind", sceSifBindRpc(&device, 0x09090900, 0), 0);
  failed += check("Power control active", device.server != NULL, 1);
  if (device.server) {
    failed +=
        check("Power control mode",
              sceSifCallRpc(&device, 2, 0, NULL, 0, reply, 16, NULL, NULL), 0);
    failed += check("Power control accepted", reply[0], 1);
  }
  for (unsigned reboot = 0; reboot < 2; ++reboot) {
    sceSifExitRpc();
    failed += check("IOP reset accepted", SifIopReset(NULL, 0), 1);
    while (!SifIopSync()) {
    }
    sceSifInitRpc(0);
    device.server = NULL;
    failed += check("Reset RPC bind", sceSifBindRpc(&device, 0x80000593, 0), 0);
    failed += check("Reset RPC active", device.server != NULL, 1);
    failed +=
        check("Reset RPC call",
              sceSifCallRpc(&device, 3, 0, NULL, 0, reply, 4, NULL, NULL), 0);
    failed += check("Reset RPC result", reply[0], 0);
  }
  serial_puts(failed ? "IOP integration FAIL\r\n" : "IOP integration PASS\r\n");
  KExit(failed);
  return failed;
}
