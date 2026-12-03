#include <stdint.h>

extern void serial_puts(const char *);
extern void scalar_hex32(const uint32_t *);
extern const uint32_t vif_vu1_code_start[], vif_vu1_code_end[];
static __attribute__((noinline)) int report(const char *name, uint32_t actual,
                                            uint32_t expected) {
  serial_puts(name);
  serial_puts(" actual=");
  scalar_hex32(&actual);
  serial_puts(" expected=");
  scalar_hex32(&expected);
  serial_puts(actual == expected ? " PASS\r\n" : " FAIL\r\n");
  return actual != expected;
}
#define REG(address) (*(volatile uint32_t *)(address))
static const uint32_t normal[4]
    __attribute__((aligned(16))) = {0x60010002, 0x12345678, 0x07002468, 0};
/* TTE sends UNPACK + its scalar from the tag's upper half, then four NOPs. */
static const uint32_t chain[8] __attribute__((aligned(16))) = {
    0x70000001, 0, 0x60010003, 0x87654321, 0, 0, 0, 0};
static const uint32_t interrupt_stream[8] __attribute__((aligned(16))) = {
    0xe0010030, 11, 0x60010031, 22, 0x07009abc, 0, 0, 0};

int vif_suite(void) {
  int errors = 0;
  /* Snapshot each observation before later uploads or acknowledgments alter it.
   * One report loop shares the output path across all integration cases. */
  static const struct {
    const char *name;
    uint32_t expected;
  } checks[] = {
      {"VIF0.unpack.x", 0xffffff80},
      {"VIF0.unpack.y", 1},
      {"VIF0.unpack.z", 0xffffffff},
      {"VIF0.unpack.w", 127},
      {"VIF0.dma.data", 0x12345678},
      {"VIF0.dma.mark", 0x2468},
      {"VIF0.dma.qwc", 0},
      {"VIF0.chain.tte", 0x87654321},
      {"VIF0.mpg.low", 0x8000033c},
      {"VIF0.mpg.high", 0x400002ff},
      {"VIF0.start.wait", 0},
      {"VIF1.base", 16},
      {"VIF1.tops", 16},
      {"VIF1.mark", 0xabcd},
      {"VIF0.independent", 0x2468},
      {"VIF0.v3.first.z", 3},
      {"VIF0.v3.second.x", 4},
      {"VIF0.v3.second.z", 6},
      {"VIF0.v3.first.mask", 0xcafebabe},
      {"VIF0.v3.second.mask", 0xfeedface},
      {"VIF0.fill.source", 1},
      {"VIF0.fill.row.x", 10},
      {"VIF0.fill.row.w", 40},
      {"VIF0.fill.following", 0x5678},
      {"VIF0.irq.prefix", 11},
      {"VIF0.irq.suffix.before", 0},
      {"VIF0.irq.pending", 16},
      {"VIF0.irq.stall", 0xc00},
      {"VIF0.irq.dma.before", 0},
      {"VIF0.irq.suffix.after", 22},
      {"VIF0.irq.dma.after", 1},
      {"VIF0.irq.marker", 0x9abc},
      {"VIF0.irq.clear", 0},
      {"VU1.add.x", 0x41300000},
      {"VU1.add.y", 0x41b00000},
      {"VU1.add.z", 0x42040000},
      {"VU1.add.w", 0x42300000},
      {"VU1.xtop", 0x300},
      {"VU1.xitop", 0x2aa},
      {"VU1.top", 0x300},
      {"VU1.tops", 0x310},
      {"VU1.resume.xtop", 0x310},
      {"VU1.resume.xitop", 0x155},
      {"VU1.upload.high", 0x800106bc},
      {"VU1.end.slot.x", 0x41300000},
      {"VU1.end.slot.y", 0x41b00000},
      {"VU1.end.slot.z", 0x42040000},
      {"VU1.end.slot.w", 0x42300000},
  };
  uint32_t actual[sizeof(checks) / sizeof(checks[0])];
  REG(0x10003810) = 1;
  /* Payload is padded to a word, not to the next FIFO quadword. */
  REG(0x10004000) = 0x6e010000;
  REG(0x10004000) = 0x7fff0180;
  actual[0] = REG(0x11004000);
  actual[1] = REG(0x11004004);
  actual[2] = REG(0x11004008);
  actual[3] = REG(0x1100400c);
  REG(0x10008010) = (uint32_t)normal;
  REG(0x10008020) = 1;
  REG(0x10008000) = 0x101;
  actual[4] = REG(0x11004020);
  actual[5] = REG(0x10003830);
  actual[6] = REG(0x10008020);
  REG(0x10008030) = (uint32_t)chain;
  REG(0x10008000) = 0x145;
  actual[7] = REG(0x11004030);
  /* Upload an E-marked NOP and its NOP delay pair using fragmented FIFO
   * writes. MSCAL must execute the uploaded program before FLUSHE returns. */
  REG(0x10004000) = 0x4a020000;
  REG(0x10004000) = 0x8000033c;
  REG(0x10004000) = 0x400002ff;
  REG(0x10004000) = 0x8000033c;
  REG(0x10004000) = 0x000002ff;
  actual[8] = REG(0x11000000);
  actual[9] = REG(0x11000004);
  REG(0x10004000) = 0x14000000;
  REG(0x10004000) = 0x10000000;
  actual[10] = REG(0x10003800) & 0x3f;
  /* VIF1 state is separate even before its VU execution provider is bound. */
  REG(0x10005000) = 0x03000010;
  REG(0x10005000) = 0x02000020;
  REG(0x10005000) = 0x0700abcd;
  actual[11] = REG(0x10003ca0);
  actual[12] = REG(0x10003cc0);
  actual[13] = REG(0x10003c30);
  actual[14] = REG(0x10003830);
  /* Protect V3's architecturally indeterminate W and check both XYZ vectors. */
  REG(0x1100410c) = 0xcafebabe;
  REG(0x1100411c) = 0xfeedface;
  REG(0x10004000) = 0x20000000;
  REG(0x10004000) = 0xc0c0c0c0;
  REG(0x10004000) = 0x78020010;
  REG(0x10004000) = 1;
  REG(0x10004000) = 2;
  REG(0x10004000) = 3;
  REG(0x10004000) = 4;
  REG(0x10004000) = 5;
  REG(0x10004000) = 6;
  actual[15] = REG(0x11004108);
  actual[16] = REG(0x11004110);
  actual[17] = REG(0x11004118);
  actual[18] = REG(0x1100410c);
  actual[19] = REG(0x1100411c);
  REG(0x10004000) = 0x30000000;
  REG(0x10004000) = 10;
  REG(0x10004000) = 20;
  REG(0x10004000) = 30;
  REG(0x10004000) = 40;
  REG(0x10004000) = 0x20000000;
  REG(0x10004000) = 0x00555500;
  REG(0x10004000) = 0x01000301;
  REG(0x10004000) = 0x7c030020;
  REG(0x10004000) = 1;
  REG(0x10004000) = 2;
  REG(0x10004000) = 3;
  REG(0x10004000) = 4;
  REG(0x10004000) = 0x07005678;
  actual[20] = REG(0x11004200);
  actual[21] = REG(0x11004210);
  actual[22] = REG(0x1100422c);
  actual[23] = REG(0x10003830);
  REG(0x10004000) = 0x01000101;
  /* Acknowledge old DMA completion, then stop after the first unpack. */
  REG(0x1000e010) = 1;
  REG(0x10008010) = (uint32_t)interrupt_stream;
  REG(0x10008020) = 2;
  REG(0x10008000) = 0x101;
  actual[24] = REG(0x11004300);
  actual[25] = REG(0x11004310);
  actual[26] = REG(0x1000f000) & 16;
  actual[27] = REG(0x10003800) & 0xc00;
  actual[28] = REG(0x1000e010) & 1;
  REG(0x1000f000) = 16;
  REG(0x10003810) = 8;
  actual[29] = REG(0x11004310);
  actual[30] = REG(0x1000e010) & 1;
  actual[31] = REG(0x10003830);
  actual[32] = REG(0x10003800) & 0xc00;
  /* The program and its working set both exceed VU0's address capacity.
   * VIF1 publishes TOP/ITOP before entering the microprogram. */
  REG(0x10003c10) = 1;
  REG(0x10005000) = 0x03000300;
  REG(0x10005000) = 0x02000010;
  REG(0x10005000) = 0x040002aa;
  REG(0x10005000) = 0x6c028000;
  static const uint32_t inputs[8] = {0x3f800000, 0x40000000, 0x40400000,
                                     0x40800000, 0x41200000, 0x41a00000,
                                     0x41f00000, 0x42200000};
  for (uint32_t i = 0; i < 8; ++i)
    REG(0x10005000) = inputs[i];
  const uint32_t count = (uint32_t)(vif_vu1_code_end - vif_vu1_code_start);
  REG(0x10005000) = 0x4a000400 | ((count / 2) << 16);
  for (uint32_t i = 0; i < count; ++i)
    REG(0x10005000) = vif_vu1_code_start[i];
  REG(0x10005000) = 0x14000400;
  REG(0x10005000) = 0x10000000;
  actual[33] = REG(0x1100f020);
  actual[34] = REG(0x1100f024);
  actual[35] = REG(0x1100f028);
  actual[36] = REG(0x1100f02c);
  actual[37] = REG(0x1100f030);
  actual[38] = REG(0x1100f040);
  actual[39] = REG(0x10003ce0);
  actual[40] = REG(0x10003cc0);
  REG(0x10005000) = 0x04000155;
  REG(0x10005000) = 0x17000000;
  actual[41] = REG(0x1100f130);
  actual[42] = REG(0x1100f140);
  actual[43] = REG(0x1100a000);
  actual[44] = REG(0x1100f150);
  actual[45] = REG(0x1100f154);
  actual[46] = REG(0x1100f158);
  actual[47] = REG(0x1100f15c);
  for (uint32_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i)
    errors += report(checks[i].name, actual[i], checks[i].expected);
  serial_puts(errors ? "EE VIF suite FAIL\r\n" : "EE VIF suite PASS\r\n");
  return errors;
}
