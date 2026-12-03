#include <kernel.h>
#include <sifcmd.h>
#include <sifrpc.h>
#include <stdint.h>

extern void serial_puts(const char *);
extern void serial_hex32(const uint32_t *);

/* Exercise the real CRT/kernel and SIF libraries without unrelated libc
 * device drivers. The host test supplies a declared, packet-based test peer. */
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
static uint32_t request[4] __attribute__((aligned(64))) = {
    0x12345678, 0x89abcdef, 0x10203040, 0xfedcba98};
static uint32_t response[4] __attribute__((aligned(64)));

int main(void) {
  int failed = 0;
  serial_puts("SIF RPC begin\r\n");
  sceSifInitCmd();
  failed += check("SIF CMD peer", sceSifGetReg(SIF_SYSREG_SUBADDR), 0x1000);
  sceSifInitRpc(0);
  failed += check("SIF RPC sreg", sceSifGetSreg(SIF_SREG_RPCINIT), 1);
  failed += check("SIF RPC sysreg", sceSifGetReg(SIF_SYSREG_RPCINIT), 1);
  failed += check("SIF bind", sceSifBindRpc(&client, 0x52454d4f, 0), 0);
  failed += check("SIF server", (uint32_t)(uintptr_t)client.server, 0x2000);
  failed += check("SIF buffer", (uint32_t)(uintptr_t)client.buf, 0x3000);
  for (unsigned i = 0; i < 2; ++i) {
    failed += check("SIF call",
                    sceSifCallRpc(&client, 7 + i, 0, request, sizeof(request),
                                  response, sizeof(response), NULL, NULL),
                    0);
    failed += check("SIF result0", response[0], 0x76543210 + i);
    failed += check("SIF result1", response[1], 0xdeadbeef);
    failed += check("SIF result2", response[2], 0x80000001);
    failed += check("SIF result3", response[3], 0xffffffff);
    failed += check("SIF packet released", client.hdr.pkt_addr == NULL, 1);
  }
  sceSifExitRpc();
  failed += check("SIF interrupt disabled",
                  *(volatile uint32_t *)0x1000e010 & (1u << 21), 0);
  serial_puts(failed ? "SIF RPC FAIL\r\n" : "SIF RPC PASS\r\n");
  /* SDK exit cleanup includes a TLB reset outside the approved static plan. */
  KExit(failed);
  return failed;
}
