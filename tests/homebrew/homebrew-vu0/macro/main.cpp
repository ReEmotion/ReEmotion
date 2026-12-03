#include "../suite.hpp"
#include "cases.hpp"
namespace vu0_macro {
// Reporting is deferred so the next upload does not traverse serial formatting.
alignas(16) static std::uint32_t observations[1024];
static std::uint32_t values[40];
// Macro-mode ACC dependencies have no automatic hardware interlock. Leave
// ample EE instructions between producers and consumers in this fixture.
#define ACC_GAP                                                                \
  "sll $0,$0,0\n\tsll $0,$0,0\n\tsll $0,$0,0\n\tsll $0,$0,0\n\t"               \
  "sll $0,$0,0\n\tsll $0,$0,0\n\tsll $0,$0,0\n\tsll $0,$0,0\n\t"
extern "C" const std::uint32_t vu0_macro_code_start[], vu0_macro_code_end[];
extern "C" void serial_puts(const char *);
extern "C" void serial_hex32(const volatile std::uint32_t *);
template <unsigned Reg> std::uint32_t read_vi() {
  std::uint32_t value;
  asm volatile("cfc2.i %0, $vi%1" : "=r"(value) : "i"(Reg) : "memory");
  return value;
}
template <unsigned Reg> void write_vi(std::uint32_t value) {
  asm volatile("ctc2 %0, $vi%1" ::"r"(value), "i"(Reg) : "memory");
}
extern "C" void vu0_run_macro() {
  write_vi<28>(2);
  auto *micro = reinterpret_cast<volatile std::uint32_t *>(0x11000000);
  const auto size = reinterpret_cast<std::uintptr_t>(vu0_macro_code_end) -
                    reinterpret_cast<std::uintptr_t>(vu0_macro_code_start);
  vu0_copy(micro, vu0_macro_code_start, size);
  auto *data = reinterpret_cast<volatile std::uint32_t *>(0x11004000);
  for (unsigned i = 0; i < 1024; ++i)
    data[i] = 0xdeadbeef;
  constexpr std::uint32_t inputs[]{0x40c00000, 0xc0000000, 0, 0x3f800000,
                                   0x3f800000, 0x40800000, 0, 0xbf800000};
  for (unsigned i = 0; i < 8; ++i)
    data[i] = inputs[i];
  // Every slot is assigned a device observation before the reporting loop.
  // Avoid a freestanding GCC memset for a large, redundant zero initializer.

  asm volatile("lqc2 $vf1, 0(%0)\n\tlqc2 $vf2, 16(%0)\n\t"
               "vsub.xyzw $vf3, $vf1, $vf2\n\tsqc2 $vf3, 256(%0)" ::"r"(data)
               : "memory");
  values[0] = read_vi<17>();
  values[1] = read_vi<16>();
  asm volatile(".set push\n\t.set noreorder\n\t"
               "vsub.xz $vf1, $vf1, $vf2\n\tsqc2 $vf1, 272(%0)\n\t"
               "vsub.xyzw $vf0, $vf1, $vf2\n\tsqc2 $vf0, 288(%0)\n\t"
               "beq $0, $0, 1f\n\tvsub.yw $vf1, $vf1, $vf2\n\t"
               "1: sqc2 $vf1, 304(%0)\n\t.set pop" ::"r"(data)
               : "memory");
  write_vi<1>(0xffff);
  write_vi<2>(1);
  asm volatile("viadd $vi3, $vi1, $vi2\n\tviadd $vi1, $vi1, $vi1\n\t"
               "viadd $vi0, $vi1, $vi2" ::
                   : "memory");
  values[2] = read_vi<3>();
  values[3] = read_vi<1>();
  values[4] = read_vi<0>();
  write_vi<4>(20);
  asm volatile("vsqi.xz $vf3, ($vi4++)" ::: "memory");
  values[5] = read_vi<4>();
  write_vi<4>(255);
  asm volatile("vsqi.xyzw $vf3, ($vi4++)" ::: "memory");
  values[6] = read_vi<4>();
  for (unsigned c = 0; c < 4; ++c)
    data[21 * 4 + c] = data[255 * 4 + c];
  write_vi<4>(255);
  // Empty-mask SQI still increments its base, without touching DataMem.
  asm volatile(".word 0x4a041b7d" ::: "memory");
  values[7] = read_vi<4>();
  asm volatile("vsqi.xyzw $vf0, ($vi0++)" ::: "memory");
  for (unsigned c = 0; c < 4; ++c)
    data[22 * 4 + c] = data[c];
  write_vi<5>(0xffff);
  write_vi<6>(23);
  write_vi<7>(24);
  // This PS2DEV GAS does not accept the manual's VISWR mnemonic. Keep literal
  // real encodings: VISWR.xw VI5,(VI6); VISWR.xyzw VI0,(VI7).
  asm volatile(".word 0x4b2533ff\n\t.word 0x4be03bff" ::: "memory");
  asm volatile("sync.l\n\tvcallms 0" ::: "memory");
  values[8] = read_vi<26>();
  asm volatile("viadd $vi3, $vi2, $vi2" ::: "memory");
  values[9] = read_vi<26>();
  for (unsigned i = 0; i < 8; ++i)
    data[8 + i] = inputs[i];
  asm volatile("lqc2 $vf1, 32(%0)\n\tlqc2 $vf2, 48(%0)\n\t"
               "vadd.xyzw $vf4, $vf1, $vf2\n\tsqc2 $vf4, 400(%0)\n\t"
               "vmul.xyzw $vf5, $vf1, $vf2\n\tsqc2 $vf5, 416(%0)\n\t"
               "vmax.xyzw $vf6, $vf1, $vf2\n\tsqc2 $vf6, 432(%0)\n\t"
               "vmini.xyzw $vf7, $vf1, $vf2\n\tsqc2 $vf7, 448(%0)" ::"r"(data)
               : "memory");
  values[13] = read_vi<17>();
  values[14] = read_vi<16>();
  asm volatile(".set push\n\t.set noreorder\n\t"
               "vmul.xz $vf4, $vf4, $vf2\n\tsqc2 $vf4, 464(%0)\n\t"
               "beq $0, $0, 1f\n\tvadd.yw $vf4, $vf4, $vf2\n\t"
               "1: sqc2 $vf4, 480(%0)\n\t.set pop" ::"r"(data)
               : "memory");
  write_vi<1>(0);
  write_vi<2>(1);
  asm volatile("visub $vi3, $vi1, $vi2" ::: "memory");
  values[10] = read_vi<3>();
  write_vi<1>(0xaa55);
  write_vi<2>(0x0ffa);
  asm volatile("viand $vi3, $vi1, $vi2\n\tvior $vi1, $vi1, $vi2" ::: "memory");
  values[11] = read_vi<3>();
  values[12] = read_vi<1>();
  asm volatile(
      ".set push\n\t.set noreorder\n\t"
      "vsub.xyzw $vf8, $vf0, $vf0\n\t" ACC_GAP
      "vadda.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 496(%0)\n\t"
      "vsuba.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 512(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 528(%0)\n\t"
      "vmadda.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 544(%0)\n\t"
      "vmsuba.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 560(%0)\n\t"
      "vmadd.xyzw $vf9, $vf1, $vf2\n\t" ACC_GAP "sqc2 $vf9, 576(%0)\n\t"
      "vmsub.xyzw $vf9, $vf1, $vf2\n\t" ACC_GAP "sqc2 $vf9, 592(%0)\n\t"
      "vadda.xz $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 608(%0)\n\t"
      "vmadd.xyzw $vf1, $vf1, $vf2\n\t" ACC_GAP
      "sqc2 $vf1, 624(%0)\n\t.set pop" ::"r"(data)
      : "memory");
  // Distinct positive scalar lanes make all four broadcasts observable. Each
  // ACC operation starts from [2,8,24,64], independently of prior results.
  constexpr std::uint32_t broadcast_inputs[]{0x3f800000, 0x40000000, 0x40400000,
                                             0x40800000, 0x40000000, 0x40800000,
                                             0x41000000, 0x41800000};
  for (unsigned i = 0; i < 8; ++i)
    data[8 + i] = broadcast_inputs[i];
  asm volatile(
      ".set push\n\t.set noreorder\n\t"
      "lqc2 $vf1, 32(%0)\n\tlqc2 $vf2, 48(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vaddx.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 640(%0)\n\t"
      "vaddy.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 656(%0)\n\t"
      "vaddz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 672(%0)\n\t"
      "vaddw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 688(%0)\n\t"
      "vsubx.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 704(%0)\n\t"
      "vsuby.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 720(%0)\n\t"
      "vsubz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 736(%0)\n\t"
      "vsubw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 752(%0)\n\t"
      "vmaddx.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 768(%0)\n\t"
      "vmaddy.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 784(%0)\n\t"
      "vmaddz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 800(%0)\n\t"
      "vmaddw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 816(%0)\n\t"
      "vmsubx.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 832(%0)\n\t"
      "vmsuby.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 848(%0)\n\t"
      "vmsubz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 864(%0)\n\t"
      "vmsubw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 880(%0)\n\t"
      "vmaxx.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 896(%0)\n\t"
      "vmaxy.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 912(%0)\n\t"
      "vmaxz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 928(%0)\n\t"
      "vmaxw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 944(%0)\n\t"
      "vminix.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 960(%0)\n\t"
      "vminiy.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 976(%0)\n\t"
      "vminiz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 992(%0)\n\t"
      "vminiw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 1008(%0)\n\t"
      "vmulx.xyzw $vf9, $vf1, $vf2x\n\t" ACC_GAP "sqc2 $vf9, 1024(%0)\n\t"
      "vmuly.xyzw $vf9, $vf1, $vf2y\n\t" ACC_GAP "sqc2 $vf9, 1040(%0)\n\t"
      "vmulz.xyzw $vf9, $vf1, $vf2z\n\t" ACC_GAP "sqc2 $vf9, 1056(%0)\n\t"
      "vmulw.xyzw $vf9, $vf1, $vf2w\n\t" ACC_GAP "sqc2 $vf9, 1072(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vaddax.xyzw $ACC, $vf1, $vf2x\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1088(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vadday.xyzw $ACC, $vf1, $vf2y\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1104(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vaddaz.xyzw $ACC, $vf1, $vf2z\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1120(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vaddaw.xyzw $ACC, $vf1, $vf2w\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1136(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vsubax.xyzw $ACC, $vf1, $vf2x\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1152(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vsubay.xyzw $ACC, $vf1, $vf2y\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1168(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vsubaz.xyzw $ACC, $vf1, $vf2z\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1184(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vsubaw.xyzw $ACC, $vf1, $vf2w\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1200(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddax.xyzw $ACC, $vf1, $vf2x\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1216(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmadday.xyzw $ACC, $vf1, $vf2y\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1232(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddaz.xyzw $ACC, $vf1, $vf2z\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1248(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddaw.xyzw $ACC, $vf1, $vf2w\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1264(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubax.xyzw $ACC, $vf1, $vf2x\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1280(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubay.xyzw $ACC, $vf1, $vf2y\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1296(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubaz.xyzw $ACC, $vf1, $vf2z\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1312(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubaw.xyzw $ACC, $vf1, $vf2w\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1328(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmulax.xyzw $ACC, $vf1, $vf2x\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1344(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmulay.xyzw $ACC, $vf1, $vf2y\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1360(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmulaz.xyzw $ACC, $vf1, $vf2z\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1376(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmulaw.xyzw $ACC, $vf1, $vf2w\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1392(%0)\n\t"
      ".set pop" ::"r"(data)
      : "memory");
  // Shared I=2 and Q=4 distinguish scalar selection independently of VF2.
  write_vi<21>(0x40000000);
  write_vi<22>(0x40800000);
  asm volatile(
      ".set push\n\t.set noreorder\n\t"
      "vmulq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1408(%0)\n\t"
      "vmaxi.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1424(%0)\n\t"
      "vmuli.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1440(%0)\n\t"
      "vminii.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1456(%0)\n\t"
      "vaddq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1472(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1488(%0)\n\t"
      "vaddi.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1504(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddi.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1520(%0)\n\t"
      "vsubq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1536(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1552(%0)\n\t"
      "vsubi.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1568(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubi.xyzw $vf9, $vf1, $I\n\t" ACC_GAP "sqc2 $vf9, 1584(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmulaq.xyzw $ACC, $vf1, $Q\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1600(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmulai.xyzw $ACC, $vf1, $I\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1616(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vaddaq.xyzw $ACC, $vf1, $Q\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1632(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddaq.xyzw $ACC, $vf1, $Q\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1648(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vaddai.xyzw $ACC, $vf1, $I\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1664(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmaddai.xyzw $ACC, $vf1, $I\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1680(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vsubaq.xyzw $ACC, $vf1, $Q\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1696(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubaq.xyzw $ACC, $vf1, $Q\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1712(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vsubai.xyzw $ACC, $vf1, $I\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1728(%0)\n\t"
      "vmula.xyzw $ACC, $vf1, $vf2\n\t" ACC_GAP
      "vmsubai.xyzw $ACC, $vf1, $I\n\t" ACC_GAP
      "vmadd.xyzw $vf9, $vf8, $vf8\n\t" ACC_GAP "sqc2 $vf9, 1744(%0)\n\t"
      ".set pop" ::"r"(data)
      : "memory");
  // Reset only controls/flags; keep the preceding VF inputs and uploaded code.
  // WAITQ is explicit so this fixture is also meaningful on hardware. Results
  // are saved before consumers overwrite flags, then printed regardless of
  // PASS.
  write_vi<28>(2);
  asm volatile("vdiv $Q, $vf1w, $vf2x\n\tvwaitq" ::: "memory");
  values[15] = read_vi<22>();
  values[16] = read_vi<16>();
  // Installed GAS emits VSQRT with reserved fsf=1; retain the manual's fsf=0.
  asm volatile("vmulq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1760(%0)\n\t"
               ".word 0x4b8203bd\n\tvwaitq" ::"r"(data)
               : "memory");
  values[17] = read_vi<22>();
  values[18] = read_vi<16>();
  asm volatile("vmulq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP "sqc2 $vf9, 1776(%0)\n\t"
               "vrsqrt $Q, $vf1w, $vf2y\n\tvwaitq" ::"r"(data)
               : "memory");
  values[19] = read_vi<22>();
  values[20] = read_vi<16>();
  asm volatile("vmulq.xyzw $vf9, $vf1, $Q\n\t" ACC_GAP
               "sqc2 $vf9, 1792(%0)" ::"r"(data)
               : "memory");
  // Unary conversion scales and raw transfers use independent source values.
  // Store each calculation before checking anything or reusing its VF inputs.
  constexpr std::uint32_t unary_inputs[]{0x3fc00000, 0xc0100000, 0x3e000000,
                                         0xbf000000};
  for (unsigned c = 0; c < 4; ++c)
    data[8 + c] = unary_inputs[c];
  asm volatile("lqc2 $vf10, 32(%0)\n\t"
               "vabs.xyzw $vf9, $vf10\n\t" ACC_GAP "sqc2 $vf9,1808(%0)\n\t"
               "vftoi0.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1824(%0)\n\t"
               "vftoi4.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1840(%0)\n\t"
               "vftoi12.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1856(%0)\n\t"
               "vftoi15.xyzw $vf9,$vf10\n\t" ACC_GAP
               "sqc2 $vf9,1872(%0)" ::"r"(data)
               : "memory");
  constexpr std::uint32_t fixed_inputs[]{24, 0xffffffdc, 2, 0xfffffff8};
  for (unsigned c = 0; c < 4; ++c)
    data[8 + c] = fixed_inputs[c];
  asm volatile("lqc2 $vf10,32(%0)\n\t"
               "vitof0.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1888(%0)\n\t"
               "vitof4.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1904(%0)\n\t"
               "vitof12.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1920(%0)\n\t"
               "vitof15.xyzw $vf9,$vf10\n\t" ACC_GAP
               "sqc2 $vf9,1936(%0)" ::"r"(data)
               : "memory");
  constexpr std::uint32_t raw_inputs[]{0xff800001, 0x80000001, 0xdeadbeef,
                                       0x80000000};
  for (unsigned c = 0; c < 4; ++c)
    data[8 + c] = raw_inputs[c];
  asm volatile("lqc2 $vf10,32(%0)\n\t"
               "vmove.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1952(%0)\n\t"
               "vmr32.xyzw $vf9,$vf10\n\t" ACC_GAP "sqc2 $vf9,1968(%0)\n\t"
               "vmr32.xz $vf10,$vf10\n\t" ACC_GAP
               "sqc2 $vf10,1984(%0)" ::"r"(data)
               : "memory");
  for (unsigned i = 0; i < 8; ++i)
    data[8 + i] = broadcast_inputs[i];
  asm volatile(".set push\n\t.set noreorder\n\t"
               "lqc2 $vf1,32(%0)\n\tlqc2 $vf2,48(%0)\n\t"
               "vmula.xyzw $ACC,$vf1,$vf2\n\t" ACC_GAP
               "vopmula.xyz $ACC,$vf1,$vf2\n\t" ACC_GAP
               "vmadd.xyzw $vf9,$vf8,$vf8\n\t" ACC_GAP "sqc2 $vf9,2000(%0)\n\t"
               "vmove.xyzw $vf3,$vf1\n\t" ACC_GAP
               "vopmsub.xyz $vf3,$vf2,$vf1\n\t" ACC_GAP "sqc2 $vf3,2016(%0)\n\t"
               "beq $0,$0,1f\n\tvnop\n\t1:\n\t.set pop" ::"r"(data)
               : "memory");
  values[21] = read_vi<17>();
  values[22] = read_vi<16>();
  write_vi<1>(14);
  asm volatile("viaddi $vi7,$vi1,-16" ::: "memory");
  values[23] = read_vi<7>();
  asm volatile("viaddi $vi8,$vi0,15" ::: "memory");
  values[24] = read_vi<8>();
  write_vi<1>(0xffff);
  asm volatile("viaddi $vi8,$vi1,1\n\t"
               "vmfir.xyzw $vf9,$vi7\n\t" ACC_GAP
               "sqc2 $vf9,2032(%0)" ::"r"(data)
               : "memory");
  values[25] = read_vi<8>();
  constexpr std::uint32_t transfer_inputs[]{0x3f923456, 0xfffedcba, 0x00008001,
                                            0x80001234};
  for (unsigned c = 0; c < 4; ++c)
    data[8 + c] = transfer_inputs[c];
  asm volatile("lqc2 $vf10,32(%0)\n\tvmtir $vi8,$vf10x" ::"r"(data) : "memory");
  values[26] = read_vi<8>();
  asm volatile("vmtir $vi8,$vf10y" ::: "memory");
  values[27] = read_vi<8>();
  asm volatile("vmtir $vi8,$vf10z" ::: "memory");
  values[28] = read_vi<8>();
  asm volatile("vmtir $vi8,$vf10w" ::: "memory");
  values[29] = read_vi<8>();
  asm volatile("vmtir $vi0,$vf10w" ::: "memory");
  values[30] = read_vi<0>();
  write_vi<3>(2);
  asm volatile("vlqi.xyzw $vf12,($vi3++)\n\t" ACC_GAP
               "sqc2 $vf12,2048(%0)" ::"r"(data)
               : "memory");
  values[31] = read_vi<3>();
  asm volatile("vmove.xyzw $vf12,$vf0\n\t" ACC_GAP
               "vlqd.xz $vf12,(--$vi3)\n\t" ACC_GAP
               "sqc2 $vf12,2064(%0)" ::"r"(data)
               : "memory");
  values[32] = read_vi<3>();
  write_vi<4>(3);
  asm volatile("vsqd.yw $vf9,(--$vi4)\n\t" ACC_GAP
               "lqc2 $vf13,32(%0)\n\tsqc2 $vf13,2080(%0)" ::"r"(data)
               : "memory");
  values[33] = read_vi<4>();
  // GAS lacks the documented VILWR mnemonic, as with VISWR in this fixture.
  asm volatile(".word 0x4a281bfe" ::: "memory"); // vilwr.w vi8,(vi3)w
  values[34] = read_vi<8>();
  asm volatile("vrinit $R,$vf10x\n\t" ACC_GAP "vrget.xyzw $vf14,$R\n\t" ACC_GAP
               "sqc2 $vf14,2096(%0)\n\t"
               "vrnext.xyzw $vf0,$R\n\t" ACC_GAP "vrget.xz $vf14,$R\n\t" ACC_GAP
               "sqc2 $vf14,2112(%0)\n\t"
               "vrxor $R,$vf10z\n\t" ACC_GAP "vrget.xyzw $vf14,$R\n\t" ACC_GAP
               "sqc2 $vf14,2128(%0)\n\t"
               // A zero destination mask still advances R.
               ".word 0x4a0e043c\n\t" ACC_GAP ::"r"(data)
               : "memory");
  values[35] = read_vi<20>();
  asm volatile("vrnext.xyzw $vf14,$R\n\t" ACC_GAP "sqc2 $vf14,2144(%0)\n\t"
               "vrinit $R,$vf0w\n\t" ACC_GAP "vrget.xyzw $vf14,$R\n\t" ACC_GAP
               "sqc2 $vf14,2160(%0)" ::"r"(data)
               : "memory");
  write_vi<18>(0);
  constexpr std::uint32_t clip_inputs[]{0x40c00000, 0xc0000000, 0, 0x3f800000,
                                        0,          0,          0, 0x40800000};
  for (unsigned c = 0; c < 8; ++c)
    data[8 + c] = clip_inputs[c];
  asm volatile("lqc2 $vf10,32(%0)\n\tlqc2 $vf11,48(%0)\n\t"
               "vclipw.xyz $vf10,$vf11w\n\t" ACC_GAP ::"r"(data)
               : "memory");
  values[36] = read_vi<18>();
  data[8] = 0;
  data[9] = 0xc0c00000;
  data[10] = 0x41000000;
  data[15] = 0xc0800000;
  asm volatile("lqc2 $vf10,32(%0)\n\tlqc2 $vf11,48(%0)\n\t"
               "vclipw.xyz $vf10,$vf11w\n\t" ACC_GAP ::"r"(data)
               : "memory");
  values[37] = read_vi<18>();
  values[38] = read_vi<17>();
  values[39] = read_vi<16>();
  vu0_copy(observations, data,
           (16 + sizeof(vu_macro_fixture::vectors) /
                     sizeof(vu_macro_fixture::vectors[0])) *
               16);
}

extern "C" int vu0_report_macro() {
  const auto *data = observations;
  int failures = 0;
  constexpr const char *lanes[]{".x", ".y", ".z", ".w"};
  auto print = [&](const char *name, const char *lane, std::uint32_t actual,
                   const std::uint32_t *expected) {
    serial_puts("VU0.MACRO.");
    serial_puts(name);
    serial_puts(lane);
    serial_puts(" actual=0x");
    serial_hex32(&actual);
    serial_puts(" expected=0x");
    serial_hex32(expected);
    serial_puts("\r\n");
    failures += actual != *expected;
  };
  for (unsigned i = 0; i < sizeof(vu_macro_fixture::vectors) /
                               sizeof(vu_macro_fixture::vectors[0]);
       ++i)
    for (unsigned c = 0; c < 4; ++c)
      print(vu_macro_fixture::vectors[i].name, lanes[c], data[(16 + i) * 4 + c],
            &vu_macro_fixture::vectors[i].expected[c]);
  for (unsigned i = 0; i < sizeof(vu_macro_fixture::scalars) /
                               sizeof(vu_macro_fixture::scalars[0]);
       ++i)
    print(vu_macro_fixture::scalars[i].name, "", values[i],
          &vu_macro_fixture::scalars[i].expected);
  serial_puts(failures ? "VU0 MACRO FAIL\r\n" : "VU0 MACRO PASS\r\n");
  return failures;
}

} // namespace vu0_macro
