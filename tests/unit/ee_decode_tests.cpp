#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "reemotion/aot/ps2_elf.hpp"
#include "reemotion/ps2/ee_decode.hpp"

#include <array>
#include <cstdlib>
#include <fstream>
#include <set>
#include <vector>

using namespace reemotion::ps2;

namespace {
using O = EeOpcode;
Operand g(std::uint8_t index, std::uint8_t width = 64) {
  return {OperandKind::reg, RegisterBank::ee_gpr, index, width, 0};
}
Operand f(unsigned index) {
  return {OperandKind::reg, RegisterBank::ee_fpr,
          static_cast<std::uint8_t>(index), 32, 0};
}
Operand c(unsigned index) {
  return {OperandKind::reg, RegisterBank::ee_cop0,
          static_cast<std::uint8_t>(index), 32, 0};
}
Operand s(std::uint64_t bits) {
  return {OperandKind::signed_immediate, RegisterBank::none, 0, 16, bits};
}
Operand u(std::uint64_t bits, std::uint8_t width = 16) {
  return {OperandKind::unsigned_immediate, RegisterBank::none, 0, width, bits};
}
Operand t(std::uint32_t address) {
  return {OperandKind::guest_target, RegisterBank::none, 0, 32, address};
}
Operand vf(unsigned index, unsigned mask = 15) {
  return {OperandKind::reg,
          RegisterBank::vu0_vf,
          static_cast<std::uint8_t>(index),
          128,
          0,
          static_cast<std::uint8_t>(mask)};
}
Operand vi(unsigned index) {
  return {OperandKind::reg, RegisterBank::vu0_vi,
          static_cast<std::uint8_t>(index), 16, 0};
}
Operand cc(unsigned index) {
  return {OperandKind::reg, RegisterBank::vu0_ccr,
          static_cast<std::uint8_t>(index), 32, 0};
}
Operand fc(unsigned index) {
  return {OperandKind::reg, RegisterBank::ee_fcr,
          static_cast<std::uint8_t>(index), 32, 0};
}
Operand mask(unsigned bits) {
  return {OperandKind::lane_mask, RegisterBank::none, 0, 4, bits};
}
Operand component(unsigned value) {
  return {OperandKind::component, RegisterBank::none, 0, 2, value};
}
Operand scalar_vf(unsigned index, unsigned lane) {
  auto operand = vf(index, 8u >> lane);
  operand.width = 32;
  return operand;
}
struct Vector {
  std::uint32_t word;
  O opcode;
  std::array<Operand, 4> operands;
  std::uint8_t count;
  const char *text;
};
// Literal machine words and expected operands, independently specified
// alongside stubs.S. Test PCs start at 0x00100000; the relocatable section
// itself starts at offset zero.
const std::array vectors{
    Vector{0x3c028000, O::LUI, {g(2), u(0x8000), {}}, 2, "lui r2, 0x00008000"},
    Vector{0x24838000,
           O::ADDIU,
           {g(3), g(4, 32), s(0xffffffffffff8000ULL)},
           3,
           "addiu r3, r4, -32768"},
    Vector{0x34c5ffff,
           O::ORI,
           {g(5), g(6), u(0xffff)},
           3,
           "ori r5, r6, 0x0000ffff"},
    Vector{0x8d07fffc,
           O::LW,
           {g(7), g(8), s(0xfffffffffffffffcULL)},
           3,
           "lw r7, -4(r8)"},
    Vector{0x31491234,
           O::ANDI,
           {g(9), g(10), u(0x1234)},
           3,
           "andi r9, r10, 0x00001234"},
    Vector{0x116c0003,
           O::BEQ,
           {g(11), g(12), t(0x00100024)},
           3,
           "beq r11, r12, 0x00100024"},
    Vector{0x000e6fc0,
           O::SLL,
           {g(13), g(14, 32), u(31, 5)},
           3,
           "sll r13, r14, 31"},
    Vector{0xa20f0004, O::SB, {g(15, 8), g(16), s(4)}, 3, "sb r15, 4(r16)"},
    Vector{0x8251ffff,
           O::LB,
           {g(17), g(18), s(0xffffffffffffffffULL)},
           3,
           "lb r17, -1(r18)"},
    Vector{0x1674ffff,
           O::BNE,
           {g(19), g(20), t(0x00100024)},
           3,
           "bne r19, r20, 0x00100024"},
    Vector{0x03e00008, O::JR, {g(31), {}, {}}, 1, "jr r31"},
    Vector{0x02d7a825, O::OR, {g(21), g(22), g(23)}, 3, "or r21, r22, r23"},
    Vector{0x0c040000, O::JAL, {t(0x00100000), {}, {}}, 1, "jal 0x00100000"},
    Vector{0x00000000, O::SLL, {g(0), g(0, 32), u(0, 5)}, 3, "sll r0, r0, 0"},
    Vector{0x03e01025, O::OR, {g(2), g(31), g(0)}, 3, "or r2, r31, r0"},
    Vector{0x241f7fff,
           O::ADDIU,
           {g(31), g(0, 32), s(32767)},
           3,
           "addiu r31, r0, 32767"},
    Vector{0x34000000, O::ORI, {g(0), g(0), u(0)}, 3, "ori r0, r0, 0x00000000"},
    Vector{0x1000ffff,
           O::BEQ,
           {g(0), g(0), t(0x00100044)},
           3,
           "beq r0, r0, 0x00100044"},
    Vector{0x17e0fffe,
           O::BNE,
           {g(31), g(0), t(0x00100044)},
           3,
           "bne r31, r0, 0x00100044"},
    Vector{0x0000f800, O::SLL, {g(31), g(0, 32), u(0, 5)}, 3, "sll r31, r0, 0"},
    Vector{0x3c00ffff, O::LUI, {g(0), u(0xffff), {}}, 2, "lui r0, 0x0000ffff"},
    Vector{0x8fe08000,
           O::LW,
           {g(0), g(31), s(0xffffffffffff8000ULL)},
           3,
           "lw r0, -32768(r31)"},
    Vector{
        0xa01f7fff, O::SB, {g(31, 8), g(0), s(32767)}, 3, "sb r31, 32767(r0)"},
    Vector{0x801f0000, O::LB, {g(31), g(0), s(0)}, 3, "lb r31, 0(r0)"},
    Vector{0x0000000c, O::SYSCALL, {u(0, 20), {}, {}}, 1, "syscall 0x00000000"},
    Vector{0x0000004c, O::SYSCALL, {u(1, 20), {}, {}}, 1, "syscall 0x00000001"},
    Vector{0x0200000c,
           O::SYSCALL,
           {u(0x80000, 20), {}, {}},
           1,
           "syscall 0x00080000"},
    Vector{0x03ffffcc,
           O::SYSCALL,
           {u(0xfffff, 20), {}, {}},
           1,
           "syscall 0x000fffff"},
    Vector{0x401a7800, O::MFC0, {g(26), c(15), {}}, 2, "mfc0 r26, c0r15"},
    Vector{0x409a8000, O::MTC0, {g(26, 32), c(16), {}}, 2, "mtc0 r26, c0r16"},
    Vector{0x2b410059, O::SLTI, {g(1), g(26), s(89)}, 3, "slti r1, r26, 89"},
    Vector{0xac620000, O::SW, {g(2, 32), g(3), s(0)}, 3, "sw r2, 0(r3)"},
    Vector{0x0000000f, O::SYNC_L, {u(0, 5), {}, {}}, 1, "sync.l 0"},
    Vector{0x0000040f, O::SYNC_P, {u(16, 5), {}, {}}, 1, "sync.p 16"},
    Vector{0xbd070000, O::CACHE, {u(7, 5), g(8), s(0)}, 3, "cache 7, 0(r8)"},
    Vector{0x42000002, O::TLBWI, {}, 0, "tlbwi"},
    Vector{0x0340f809, O::JALR, {g(31), g(26), {}}, 2, "jalr r31, r26"},
    Vector{0x04400001,
           O::BLTZ,
           {g(2), t(0x0010009c), {}},
           2,
           "bltz r2, 0x0010009c"},
    Vector{0x00000000, O::SLL, {g(0), g(0, 32), u(0, 5)}, 3, "sll r0, r0, 0"},
    Vector{0x00641021,
           O::ADDU,
           {g(2, 64), g(3, 32), g(4, 32)},
           3,
           "addu r2, r3, r4"},
    Vector{0x00641023,
           O::SUBU,
           {g(2, 64), g(3, 32), g(4, 32)},
           3,
           "subu r2, r3, r4"},
    Vector{0x00641024,
           O::AND,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "and r2, r3, r4"},
    Vector{0x00641026,
           O::XOR,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "xor r2, r3, r4"},
    Vector{0x00641027,
           O::NOR,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "nor r2, r3, r4"},
    Vector{0x0064102a,
           O::SLT,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "slt r2, r3, r4"},
    Vector{0x0064102b,
           O::SLTU,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "sltu r2, r3, r4"},
    Vector{0x0064102d,
           O::DADDU,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "daddu r2, r3, r4"},
    Vector{0x0064102f,
           O::DSUBU,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "dsubu r2, r3, r4"},
    Vector{0x0064100a,
           O::MOVZ,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "movz r2, r3, r4"},
    Vector{0x0064100b,
           O::MOVN,
           {g(2, 64), g(3, 64), g(4, 64)},
           3,
           "movn r2, r3, r4"},
    Vector{0x00641018,
           O::MULT,
           {g(2, 64), g(3, 32), g(4, 32)},
           3,
           "mult r2, r3, r4"},
    Vector{0x00641019,
           O::MULTU,
           {g(2, 64), g(3, 32), g(4, 32)},
           3,
           "multu r2, r3, r4"},
    Vector{0x706414a9,
           O::POR,
           {g(2, 128), g(3, 128), g(4, 128)},
           3,
           "por r2, r3, r4"},
    Vector{0x70641018,
           O::MULT1,
           {g(2, 64), g(3, 32), g(4, 32)},
           3,
           "mult1 r2, r3, r4"},
    Vector{0x70641019,
           O::MULTU1,
           {g(2, 64), g(3, 32), g(4, 32)},
           3,
           "multu1 r2, r3, r4"},
    Vector{0x0064001a, O::DIV, {g(3, 32), g(4, 32), {}}, 2, "div r3, r4"},
    Vector{0x0064001b, O::DIVU, {g(3, 32), g(4, 32), {}}, 2, "divu r3, r4"},
    Vector{0x7064001a, O::DIV1, {g(3, 32), g(4, 32), {}}, 2, "div1 r3, r4"},
    Vector{0x7064001b, O::DIVU1, {g(3, 32), g(4, 32), {}}, 2, "divu1 r3, r4"},
    Vector{0x00001010, O::MFHI, {g(2, 64), {}, {}}, 1, "mfhi r2"},
    Vector{0x00001012, O::MFLO, {g(2, 64), {}, {}}, 1, "mflo r2"},
    Vector{0x70001010, O::MFHI1, {g(2, 64), {}, {}}, 1, "mfhi1 r2"},
    Vector{0x70001012, O::MFLO1, {g(2, 64), {}, {}}, 1, "mflo1 r2"},
    Vector{0x00600013, O::MTLO, {g(3, 64), {}, {}}, 1, "mtlo r3"},
    Vector{
        0x000411c2, O::SRL, {g(2, 64), g(4, 32), u(7, 5)}, 3, "srl r2, r4, 7"},
    Vector{
        0x000411c3, O::SRA, {g(2, 64), g(4, 32), u(7, 5)}, 3, "sra r2, r4, 7"},
    Vector{0x000411f8,
           O::DSLL,
           {g(2, 64), g(4, 64), u(7, 5)},
           3,
           "dsll r2, r4, 7"},
    Vector{0x000411fa,
           O::DSRL,
           {g(2, 64), g(4, 64), u(7, 5)},
           3,
           "dsrl r2, r4, 7"},
    Vector{0x000411fb,
           O::DSRA,
           {g(2, 64), g(4, 64), u(7, 5)},
           3,
           "dsra r2, r4, 7"},
    Vector{0x000411fc,
           O::DSLL32,
           {g(2, 64), g(4, 64), u(7, 5)},
           3,
           "dsll32 r2, r4, 7"},
    Vector{0x000411fe,
           O::DSRL32,
           {g(2, 64), g(4, 64), u(7, 5)},
           3,
           "dsrl32 r2, r4, 7"},
    Vector{0x000411ff,
           O::DSRA32,
           {g(2, 64), g(4, 64), u(7, 5)},
           3,
           "dsra32 r2, r4, 7"},
    Vector{0x00641004,
           O::SLLV,
           {g(2, 64), g(4, 32), g(3, 64)},
           3,
           "sllv r2, r4, r3"},
    Vector{0x00641006,
           O::SRLV,
           {g(2, 64), g(4, 32), g(3, 64)},
           3,
           "srlv r2, r4, r3"},
    Vector{0x00641007,
           O::SRAV,
           {g(2, 64), g(4, 32), g(3, 64)},
           3,
           "srav r2, r4, r3"},
    Vector{0x00641014,
           O::DSLLV,
           {g(2, 64), g(4, 64), g(3, 64)},
           3,
           "dsllv r2, r4, r3"},
    Vector{0x00641016,
           O::DSRLV,
           {g(2, 64), g(4, 64), g(3, 64)},
           3,
           "dsrlv r2, r4, r3"},
    Vector{0x00641017,
           O::DSRAV,
           {g(2, 64), g(4, 64), g(3, 64)},
           3,
           "dsrav r2, r4, r3"},
    Vector{0x2062ffff,
           O::ADDI,
           {g(2, 64), g(3, 32), s(0xffffffffffffffffULL)},
           3,
           "addi r2, r3, -1"},
    Vector{0x6462ffff,
           O::DADDIU,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "daddiu r2, r3, -1"},
    Vector{0x2c62ffff,
           O::SLTIU,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "sltiu r2, r3, -1"},
    Vector{0x3862ffff,
           O::XORI,
           {g(2, 64), g(3, 64), u(65535, 16)},
           3,
           "xori r2, r3, 0x0000ffff"},
    Vector{0x9062ffff,
           O::LBU,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "lbu r2, -1(r3)"},
    Vector{0x8462ffff,
           O::LH,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "lh r2, -1(r3)"},
    Vector{0x9462ffff,
           O::LHU,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "lhu r2, -1(r3)"},
    Vector{0xdc62ffff,
           O::LD,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "ld r2, -1(r3)"},
    Vector{0xfc62ffff,
           O::SD,
           {g(2, 64), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "sd r2, -1(r3)"},
    Vector{0xa462ffff,
           O::SH,
           {g(2, 16), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "sh r2, -1(r3)"},
    Vector{0x7862fff0,
           O::LQ,
           {g(2, 128), g(3, 64), s(0xfffffffffffffff0ULL)},
           3,
           "lq r2, -16(r3)"},
    Vector{0x7c62fff0,
           O::SQ,
           {g(2, 128), g(3, 64), s(0xfffffffffffffff0ULL)},
           3,
           "sq r2, -16(r3)"},
    Vector{0xc462ffff,
           O::LWC1,
           {f(2), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "lwc1 f2, -1(r3)"},
    Vector{0xe462ffff,
           O::SWC1,
           {f(2), g(3, 64), s(0xffffffffffffffffULL)},
           3,
           "swc1 f2, -1(r3)"},
    Vector{0x0461ffff,
           O::BGEZ,
           {g(3, 64), t(0x00100170), {}},
           2,
           "bgez r3, 0x00100170"},
    Vector{0x0471ffff,
           O::BGEZAL,
           {g(3, 64), t(0x00100174), {}},
           2,
           "bgezal r3, 0x00100174"},
    Vector{0x1c60ffff,
           O::BGTZ,
           {g(3, 64), t(0x00100178), {}},
           2,
           "bgtz r3, 0x00100178"},
    Vector{0x1860ffff,
           O::BLEZ,
           {g(3, 64), t(0x0010017c), {}},
           2,
           "blez r3, 0x0010017c"},
    Vector{0x5064ffff,
           O::BEQL,
           {g(3, 64), g(4, 64), t(0x00100180)},
           3,
           "beql r3, r4, 0x00100180"},
    Vector{0x5464ffff,
           O::BNEL,
           {g(3, 64), g(4, 64), t(0x00100184)},
           3,
           "bnel r3, r4, 0x00100184"},
    Vector{0x08040000, O::J, {t(0x00100000), {}, {}}, 1, "j 0x00100000"},
    Vector{0x000001cd, O::BREAK, {u(7, 20), {}, {}}, 1, "break 0x00000007"},
    Vector{0x70641428,
           O::PADDUW,
           {g(2, 128), g(3, 128), g(4, 128)},
           3,
           "padduw r2, r3, r4"},
    Vector{0x00600011, O::MTHI, {g(3), {}, {}}, 1, "mthi r3"},
    Vector{0x70600011, O::MTHI1, {g(3), {}, {}}, 1, "mthi1 r3"},
    Vector{0x70600013, O::MTLO1, {g(3), {}, {}}, 1, "mtlo1 r3"},
    Vector{0x00600029, O::MTSA, {g(3), {}, {}}, 1, "mtsa r3"},
    Vector{0x42000039, O::DI, {}, 0, "di"},
    Vector{0x42000038, O::EI, {}, 0, "ei"},
    Vector{0x42000018, O::ERET, {}, 0, "eret"},
    Vector{0x4842e000,
           O::CFC2,
           {g(2), cc(28), u(0, 1)},
           3,
           "cfc2 r2, c2r28, 0x00000000"},
    Vector{0x48420801,
           O::CFC2,
           {g(2), cc(1), u(1, 1)},
           3,
           "cfc2 r2, c2r1, 0x00000001"},
    Vector{0x48c4e000,
           O::CTC2,
           {g(4, 32), cc(28), u(0, 1)},
           3,
           "ctc2 r4, c2r28, 0x00000000"},
    Vector{0x48230800,
           O::QMFC2,
           {g(3, 128), vf(1), u(0, 1)},
           3,
           "qmfc2 r3, vf1, 0x00000000"},
    Vector{0x48a30801,
           O::QMTC2,
           {g(3, 128), vf(1), u(1, 1)},
           3,
           "qmtc2 r3, vf1, 0x00000001"},
    Vector{0x4be0006c,
           O::VSUB,
           {vf(1), vf(0), vf(0), mask(15)},
           4,
           "vsub vf1, vf0, vf0, 15"},
    Vector{0x4be208e8,
           O::VADD,
           {vf(3), vf(1), vf(2), mask(15)},
           4,
           "vadd vf3, vf1, vf2, 15"},
    Vector{0x4be208ea,
           O::VMUL,
           {vf(3), vf(1), vf(2), mask(15)},
           4,
           "vmul vf3, vf1, vf2, 15"},
    Vector{0x4be208eb,
           O::VMAX,
           {vf(3), vf(1), vf(2), mask(15)},
           4,
           "vmax vf3, vf1, vf2, 15"},
    Vector{0x4be208ef,
           O::VMINI,
           {vf(3), vf(1), vf(2), mask(15)},
           4,
           "vmini vf3, vf1, vf2, 15"},
    Vector{
        0x4a0208f1, O::VISUB, {vi(3), vi(1), vi(2)}, 3, "visub vi3, vi1, vi2"},
    Vector{
        0x4a0208f4, O::VIAND, {vi(3), vi(1), vi(2)}, 3, "viand vi3, vi1, vi2"},
    Vector{0x4a0208f5, O::VIOR, {vi(3), vi(1), vi(2)}, 3, "vior vi3, vi1, vi2"},
    Vector{
        0x4be10b7d, O::VSQI, {vf(1), vi(1), mask(15)}, 3, "vsqi vf1, vi1, 15"},
    Vector{
        0x4b000bff, O::VISWR, {vi(0), vi(1), mask(8)}, 3, "viswr vi0, vi1, 8"},
    Vector{
        0x4a000070, O::VIADD, {vi(1), vi(0), vi(0)}, 3, "viadd vi1, vi0, vi0"},
    Vector{0x44021800, O::MFC1, {g(2), f(3)}, 2, "mfc1 r2, f3"},
    Vector{0x44821800, O::MTC1, {g(2, 32), f(3)}, 2, "mtc1 r2, f3"},
    Vector{0x4442f800, O::CFC1, {g(2), fc(31)}, 2, "cfc1 r2, fcr31"},
    Vector{0x44c2f800, O::CTC1, {g(2, 32), fc(31)}, 2, "ctc1 r2, fcr31"},
    Vector{0x46010018, O::ADDA_S, {f(0), f(1)}, 2, "adda.s f0, f1"},
    Vector{0x9c62ffff, O::LWU, {g(2), g(3), s(~0ULL)}, 3, "lwu r2, -1(r3)"},
    Vector{0x68620007, O::LDL, {g(2), g(3), s(7)}, 3, "ldl r2, 7(r3)"},
    Vector{0x6c620000, O::LDR, {g(2), g(3), s(0)}, 3, "ldr r2, 0(r3)"},
    Vector{0x88620003, O::LWL, {g(2), g(3), s(3)}, 3, "lwl r2, 3(r3)"},
    Vector{0x98620000, O::LWR, {g(2), g(3), s(0)}, 3, "lwr r2, 0(r3)"},
    Vector{0xb0620007, O::SDL, {g(2), g(3), s(7)}, 3, "sdl r2, 7(r3)"},
    Vector{0xb4620000, O::SDR, {g(2), g(3), s(0)}, 3, "sdr r2, 0(r3)"},
    Vector{0xa8620003, O::SWL, {g(2, 32), g(3), s(3)}, 3, "swl r2, 3(r3)"},
    Vector{0xb8620000, O::SWR, {g(2, 32), g(3), s(0)}, 3, "swr r2, 0(r3)"},
    Vector{0x46041880, O::ADD_S, {f(2), f(3), f(4)}, 3, "add.s f2, f3, f4"},
    Vector{0x46041881, O::SUB_S, {f(2), f(3), f(4)}, 3, "sub.s f2, f3, f4"},
    Vector{0x46041882, O::MUL_S, {f(2), f(3), f(4)}, 3, "mul.s f2, f3, f4"},
    Vector{0x46041883, O::DIV_S, {f(2), f(3), f(4)}, 3, "div.s f2, f3, f4"},
    Vector{0x46040084, O::SQRT_S, {f(2), f(4)}, 2, "sqrt.s f2, f4"},
    Vector{0x46001885, O::ABS_S, {f(2), f(3)}, 2, "abs.s f2, f3"},
    Vector{0x46001886, O::MOV_S, {f(2), f(3)}, 2, "mov.s f2, f3"},
    Vector{0x46001887, O::NEG_S, {f(2), f(3)}, 2, "neg.s f2, f3"},
    Vector{0x46041896, O::RSQRT_S, {f(2), f(3), f(4)}, 3, "rsqrt.s f2, f3, f4"},
    Vector{0x46041819, O::SUBA_S, {f(3), f(4)}, 2, "suba.s f3, f4"},
    Vector{0x4604181a, O::MULA_S, {f(3), f(4)}, 2, "mula.s f3, f4"},
    Vector{0x4604189c, O::MADD_S, {f(2), f(3), f(4)}, 3, "madd.s f2, f3, f4"},
    Vector{0x4604189d, O::MSUB_S, {f(2), f(3), f(4)}, 3, "msub.s f2, f3, f4"},
    Vector{0x4604181e, O::MADDA_S, {f(3), f(4)}, 2, "madda.s f3, f4"},
    Vector{0x4604181f, O::MSUBA_S, {f(3), f(4)}, 2, "msuba.s f3, f4"},
    Vector{0x460418a8, O::MAX_S, {f(2), f(3), f(4)}, 3, "max.s f2, f3, f4"},
    Vector{0x460418a9, O::MIN_S, {f(2), f(3), f(4)}, 3, "min.s f2, f3, f4"},
    Vector{0x46041830, O::C_F_S, {f(3), f(4)}, 2, "c.f.s f3, f4"},
    Vector{0x46041832, O::C_EQ_S, {f(3), f(4)}, 2, "c.eq.s f3, f4"},
    Vector{0x46041834, O::C_LT_S, {f(3), f(4)}, 2, "c.lt.s f3, f4"},
    Vector{0x46041836, O::C_LE_S, {f(3), f(4)}, 2, "c.le.s f3, f4"},
    Vector{0x468018a0, O::CVT_S_W, {f(2), f(3)}, 2, "cvt.s.w f2, f3"},
    Vector{0x460018a4, O::CVT_W_S, {f(2), f(3)}, 2, "cvt.w.s f2, f3"},
    Vector{0x4500ffff, O::BC1F, {t(0x00100284)}, 1, "bc1f 0x00100284"},
    Vector{0x4501ffff, O::BC1T, {t(0x00100288)}, 1, "bc1t 0x00100288"},
    Vector{0x4502ffff, O::BC1FL, {t(0x0010028c)}, 1, "bc1fl 0x0010028c"},
    Vector{0x4503ffff, O::BC1TL, {t(0x00100290)}, 1, "bc1tl 0x00100290"},
    Vector{0x4a000038, O::VCALLMS, {u(0, 15)}, 1, "vcallms 0x00000000"},
    Vector{0x4a000078, O::VCALLMS, {u(1, 15)}, 1, "vcallms 0x00000001"},
    Vector{0x4a00d839, O::VCALLMSR, {cc(27)}, 1, "vcallmsr c2r27"},
    Vector{0x4be208e9,
           O::VMADD,
           {vf(3), vf(1), vf(2), mask(15)},
           4,
           "vmadd vf3, vf1, vf2, 15"},
    Vector{0x4be208ed,
           O::VMSUB,
           {vf(3), vf(1), vf(2), mask(15)},
           4,
           "vmsub vf3, vf1, vf2, 15"},
    // Installed GAS spells these commutative sources in the opposite field
    // order. Expectations name the actual fs/ft bits, not disassembler aliases.
    Vector{0x4be112bc,
           O::VADDA,
           {vf(2), vf(1), mask(15)},
           3,
           "vadda vf2, vf1, 15"},
    Vector{0x4be20afc,
           O::VSUBA,
           {vf(1), vf(2), mask(15)},
           3,
           "vsuba vf1, vf2, 15"},
    Vector{0x4be20abe,
           O::VMULA,
           {vf(1), vf(2), mask(15)},
           3,
           "vmula vf1, vf2, 15"},
    Vector{0x4be20abd,
           O::VMADDA,
           {vf(1), vf(2), mask(15)},
           3,
           "vmadda vf1, vf2, 15"},
    Vector{0x4be112fd,
           O::VMSUBA,
           {vf(2), vf(1), mask(15)},
           3,
           "vmsuba vf2, vf1, 15"},
    Vector{0x4be208c0,
           O::VADDX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vaddx vf3, vf1, vf2, 15"},
    Vector{0x4be208c1,
           O::VADDY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vaddy vf3, vf1, vf2, 15"},
    Vector{0x4be208c2,
           O::VADDZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vaddz vf3, vf1, vf2, 15"},
    Vector{0x4be208c3,
           O::VADDW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vaddw vf3, vf1, vf2, 15"},
    Vector{0x4be208c4,
           O::VSUBX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vsubx vf3, vf1, vf2, 15"},
    Vector{0x4be208c5,
           O::VSUBY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vsuby vf3, vf1, vf2, 15"},
    Vector{0x4be208c6,
           O::VSUBZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vsubz vf3, vf1, vf2, 15"},
    Vector{0x4be208c7,
           O::VSUBW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vsubw vf3, vf1, vf2, 15"},
    Vector{0x4be208c8,
           O::VMADDX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vmaddx vf3, vf1, vf2, 15"},
    Vector{0x4be208c9,
           O::VMADDY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vmaddy vf3, vf1, vf2, 15"},
    Vector{0x4be208ca,
           O::VMADDZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vmaddz vf3, vf1, vf2, 15"},
    Vector{0x4be208cb,
           O::VMADDW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vmaddw vf3, vf1, vf2, 15"},
    Vector{0x4be208cc,
           O::VMSUBX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vmsubx vf3, vf1, vf2, 15"},
    Vector{0x4be208cd,
           O::VMSUBY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vmsuby vf3, vf1, vf2, 15"},
    Vector{0x4be208ce,
           O::VMSUBZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vmsubz vf3, vf1, vf2, 15"},
    Vector{0x4be208cf,
           O::VMSUBW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vmsubw vf3, vf1, vf2, 15"},
    Vector{0x4be208d0,
           O::VMAXX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vmaxx vf3, vf1, vf2, 15"},
    Vector{0x4be208d1,
           O::VMAXY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vmaxy vf3, vf1, vf2, 15"},
    Vector{0x4be208d2,
           O::VMAXZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vmaxz vf3, vf1, vf2, 15"},
    Vector{0x4be208d3,
           O::VMAXW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vmaxw vf3, vf1, vf2, 15"},
    Vector{0x4be208d4,
           O::VMINIX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vminix vf3, vf1, vf2, 15"},
    Vector{0x4be208d5,
           O::VMINIY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vminiy vf3, vf1, vf2, 15"},
    Vector{0x4be208d6,
           O::VMINIZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vminiz vf3, vf1, vf2, 15"},
    Vector{0x4be208d7,
           O::VMINIW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vminiw vf3, vf1, vf2, 15"},
    Vector{0x4be208d8,
           O::VMULX,
           {vf(3), vf(1), vf(2, 8), mask(15)},
           4,
           "vmulx vf3, vf1, vf2, 15"},
    Vector{0x4be208d9,
           O::VMULY,
           {vf(3), vf(1), vf(2, 4), mask(15)},
           4,
           "vmuly vf3, vf1, vf2, 15"},
    Vector{0x4be208da,
           O::VMULZ,
           {vf(3), vf(1), vf(2, 2), mask(15)},
           4,
           "vmulz vf3, vf1, vf2, 15"},
    Vector{0x4be208db,
           O::VMULW,
           {vf(3), vf(1), vf(2, 1), mask(15)},
           4,
           "vmulw vf3, vf1, vf2, 15"},
    Vector{0x4be2083c,
           O::VADDAX,
           {vf(1), vf(2, 8), mask(15)},
           3,
           "vaddax vf1, vf2, 15"},
    Vector{0x4be2083d,
           O::VADDAY,
           {vf(1), vf(2, 4), mask(15)},
           3,
           "vadday vf1, vf2, 15"},
    Vector{0x4be2083e,
           O::VADDAZ,
           {vf(1), vf(2, 2), mask(15)},
           3,
           "vaddaz vf1, vf2, 15"},
    Vector{0x4be2083f,
           O::VADDAW,
           {vf(1), vf(2, 1), mask(15)},
           3,
           "vaddaw vf1, vf2, 15"},
    Vector{0x4be2087c,
           O::VSUBAX,
           {vf(1), vf(2, 8), mask(15)},
           3,
           "vsubax vf1, vf2, 15"},
    Vector{0x4be2087d,
           O::VSUBAY,
           {vf(1), vf(2, 4), mask(15)},
           3,
           "vsubay vf1, vf2, 15"},
    Vector{0x4be2087e,
           O::VSUBAZ,
           {vf(1), vf(2, 2), mask(15)},
           3,
           "vsubaz vf1, vf2, 15"},
    Vector{0x4be2087f,
           O::VSUBAW,
           {vf(1), vf(2, 1), mask(15)},
           3,
           "vsubaw vf1, vf2, 15"},
    Vector{0x4be208bc,
           O::VMADDAX,
           {vf(1), vf(2, 8), mask(15)},
           3,
           "vmaddax vf1, vf2, 15"},
    Vector{0x4be208bd,
           O::VMADDAY,
           {vf(1), vf(2, 4), mask(15)},
           3,
           "vmadday vf1, vf2, 15"},
    Vector{0x4be208be,
           O::VMADDAZ,
           {vf(1), vf(2, 2), mask(15)},
           3,
           "vmaddaz vf1, vf2, 15"},
    Vector{0x4be208bf,
           O::VMADDAW,
           {vf(1), vf(2, 1), mask(15)},
           3,
           "vmaddaw vf1, vf2, 15"},
    Vector{0x4be208fc,
           O::VMSUBAX,
           {vf(1), vf(2, 8), mask(15)},
           3,
           "vmsubax vf1, vf2, 15"},
    Vector{0x4be208fd,
           O::VMSUBAY,
           {vf(1), vf(2, 4), mask(15)},
           3,
           "vmsubay vf1, vf2, 15"},
    Vector{0x4be208fe,
           O::VMSUBAZ,
           {vf(1), vf(2, 2), mask(15)},
           3,
           "vmsubaz vf1, vf2, 15"},
    Vector{0x4be208ff,
           O::VMSUBAW,
           {vf(1), vf(2, 1), mask(15)},
           3,
           "vmsubaw vf1, vf2, 15"},
    Vector{0x4be209bc,
           O::VMULAX,
           {vf(1), vf(2, 8), mask(15)},
           3,
           "vmulax vf1, vf2, 15"},
    Vector{0x4be209bd,
           O::VMULAY,
           {vf(1), vf(2, 4), mask(15)},
           3,
           "vmulay vf1, vf2, 15"},
    Vector{0x4be209be,
           O::VMULAZ,
           {vf(1), vf(2, 2), mask(15)},
           3,
           "vmulaz vf1, vf2, 15"},
    Vector{0x4be209bf,
           O::VMULAW,
           {vf(1), vf(2, 1), mask(15)},
           3,
           "vmulaw vf1, vf2, 15"},
    Vector{0x4be008dc,
           O::VMULQ,
           {vf(3), vf(1), cc(22), mask(15)},
           4,
           "vmulq vf3, vf1, c2r22, 15"},
    Vector{0x4be008dd,
           O::VMAXI,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vmaxi vf3, vf1, c2r21, 15"},
    Vector{0x4be008de,
           O::VMULI,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vmuli vf3, vf1, c2r21, 15"},
    Vector{0x4be008df,
           O::VMINII,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vminii vf3, vf1, c2r21, 15"},
    Vector{0x4be008e0,
           O::VADDQ,
           {vf(3), vf(1), cc(22), mask(15)},
           4,
           "vaddq vf3, vf1, c2r22, 15"},
    Vector{0x4be008e1,
           O::VMADDQ,
           {vf(3), vf(1), cc(22), mask(15)},
           4,
           "vmaddq vf3, vf1, c2r22, 15"},
    Vector{0x4be008e2,
           O::VADDI,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vaddi vf3, vf1, c2r21, 15"},
    Vector{0x4be008e3,
           O::VMADDI,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vmaddi vf3, vf1, c2r21, 15"},
    Vector{0x4be008e4,
           O::VSUBQ,
           {vf(3), vf(1), cc(22), mask(15)},
           4,
           "vsubq vf3, vf1, c2r22, 15"},
    Vector{0x4be008e5,
           O::VMSUBQ,
           {vf(3), vf(1), cc(22), mask(15)},
           4,
           "vmsubq vf3, vf1, c2r22, 15"},
    Vector{0x4be008e6,
           O::VSUBI,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vsubi vf3, vf1, c2r21, 15"},
    Vector{0x4be008e7,
           O::VMSUBI,
           {vf(3), vf(1), cc(21), mask(15)},
           4,
           "vmsubi vf3, vf1, c2r21, 15"},
    Vector{0x4be009fc,
           O::VMULAQ,
           {vf(1), cc(22), mask(15)},
           3,
           "vmulaq vf1, c2r22, 15"},
    Vector{0x4be009fe,
           O::VMULAI,
           {vf(1), cc(21), mask(15)},
           3,
           "vmulai vf1, c2r21, 15"},
    Vector{0x4be00a3c,
           O::VADDAQ,
           {vf(1), cc(22), mask(15)},
           3,
           "vaddaq vf1, c2r22, 15"},
    Vector{0x4be00a3d,
           O::VMADDAQ,
           {vf(1), cc(22), mask(15)},
           3,
           "vmaddaq vf1, c2r22, 15"},
    Vector{0x4be00a3e,
           O::VADDAI,
           {vf(1), cc(21), mask(15)},
           3,
           "vaddai vf1, c2r21, 15"},
    Vector{0x4be00a3f,
           O::VMADDAI,
           {vf(1), cc(21), mask(15)},
           3,
           "vmaddai vf1, c2r21, 15"},
    Vector{0x4be00a7c,
           O::VSUBAQ,
           {vf(1), cc(22), mask(15)},
           3,
           "vsubaq vf1, c2r22, 15"},
    Vector{0x4be00a7d,
           O::VMSUBAQ,
           {vf(1), cc(22), mask(15)},
           3,
           "vmsubaq vf1, c2r22, 15"},
    Vector{0x4be00a7e,
           O::VSUBAI,
           {vf(1), cc(21), mask(15)},
           3,
           "vsubai vf1, c2r21, 15"},
    Vector{0x4be00a7f,
           O::VMSUBAI,
           {vf(1), cc(21), mask(15)},
           3,
           "vmsubai vf1, c2r21, 15"},
    Vector{0x4a820bbc,
           O::VDIV,
           {scalar_vf(1, 0), component(0), scalar_vf(2, 1), component(1)},
           4,
           "vdiv vf1, 0, vf2, 1"},
    Vector{0x4b0203bd,
           O::VSQRT,
           {scalar_vf(2, 2), component(2)},
           2,
           "vsqrt vf2, 2"},
    Vector{0x4a620bbe,
           O::VRSQRT,
           {scalar_vf(1, 3), component(3), scalar_vf(2, 0), component(0)},
           4,
           "vrsqrt vf1, 3, vf2, 0"},
    Vector{0x4a0003bf, O::VWAITQ, {}, 0, "vwaitq"},
    Vector{
        0x4be209fd, O::VABS, {vf(2), vf(1), mask(15)}, 3, "vabs vf2, vf1, 15"},
    Vector{0x4be2097c,
           O::VFTOI0,
           {vf(2), vf(1), mask(15)},
           3,
           "vftoi0 vf2, vf1, 15"},
    Vector{0x4be2097d,
           O::VFTOI4,
           {vf(2), vf(1), mask(15)},
           3,
           "vftoi4 vf2, vf1, 15"},
    Vector{0x4be2097e,
           O::VFTOI12,
           {vf(2), vf(1), mask(15)},
           3,
           "vftoi12 vf2, vf1, 15"},
    Vector{0x4be2097f,
           O::VFTOI15,
           {vf(2), vf(1), mask(15)},
           3,
           "vftoi15 vf2, vf1, 15"},
    Vector{0x4be2093c,
           O::VITOF0,
           {vf(2), vf(1), mask(15)},
           3,
           "vitof0 vf2, vf1, 15"},
    Vector{0x4be2093d,
           O::VITOF4,
           {vf(2), vf(1), mask(15)},
           3,
           "vitof4 vf2, vf1, 15"},
    Vector{0x4be2093e,
           O::VITOF12,
           {vf(2), vf(1), mask(15)},
           3,
           "vitof12 vf2, vf1, 15"},
    Vector{0x4be2093f,
           O::VITOF15,
           {vf(2), vf(1), mask(15)},
           3,
           "vitof15 vf2, vf1, 15"},
    Vector{0x4be20b3c,
           O::VMOVE,
           {vf(2), vf(1), mask(15)},
           3,
           "vmove vf2, vf1, 15"},
    Vector{0x4be20b3d,
           O::VMR32,
           {vf(2), vf(1), mask(15)},
           3,
           "vmr32 vf2, vf1, 15"},
    Vector{0x4bc20afe,
           O::VOPMULA,
           {vf(1, 14), vf(2, 14), mask(14)},
           3,
           "vopmula vf1, vf2, 14"},
    Vector{0x4bc208ee,
           O::VOPMSUB,
           {vf(3, 14), vf(1, 14), vf(2, 14), mask(14)},
           4,
           "vopmsub vf3, vf1, vf2, 14"},
    Vector{0x4a0002ff, O::VNOP, {}, 0, "vnop"},
    Vector{0x4a020c32,
           O::VIADDI,
           {vi(2),
            vi(1),
            {OperandKind::signed_immediate, RegisterBank::none, 0, 5,
             UINT64_C(0xfffffffffffffff0)}},
           3,
           "viaddi vi2, vi1, -16"},
    Vector{0x4be20bfd,
           O::VMFIR,
           {vf(2), vi(1), mask(15)},
           3,
           "vmfir vf2, vi1, 15"},
    Vector{0x4a420bfc,
           O::VMTIR,
           {vi(2), scalar_vf(1, 2), component(2)},
           3,
           "vmtir vi2, vf1, 2"},
    Vector{
        0x4be20b7c, O::VLQI, {vf(2), vi(1), mask(15)}, 3, "vlqi vf2, vi1, 15"},
    Vector{
        0x4be20b7e, O::VLQD, {vf(2), vi(1), mask(15)}, 3, "vlqd vf2, vi1, 15"},
    Vector{
        0x4be20b7f, O::VSQD, {vf(1), vi(2), mask(15)}, 3, "vsqd vf1, vi2, 15"},
    Vector{
        0x4b020bfe, O::VILWR, {vi(2), vi(1), mask(8)}, 3, "vilwr vi2, vi1, 8"},
    Vector{0x4be2043d, O::VRGET, {vf(2), mask(15)}, 2, "vrget vf2, 15"},
    Vector{0x4be2043c, O::VRNEXT, {vf(2), mask(15)}, 2, "vrnext vf2, 15"},
    Vector{0x4a600c3e,
           O::VRINIT,
           {scalar_vf(1, 3), component(3)},
           2,
           "vrinit vf1, 3"},
    Vector{0x4a200c3f,
           O::VRXOR,
           {scalar_vf(1, 1), component(1)},
           2,
           "vrxor vf1, 1"},
    Vector{0x4bc209ff,
           O::VCLIP,
           {vf(1, 14), scalar_vf(2, 3), mask(14)},
           3,
           "vclipw vf1, vf2, 14"},
    Vector{0x41000000, O::BC0F, {t(0x00100450)}, 1, "bc0f 0x00100450"},
    Vector{0x4101ffff, O::BC0T, {t(0x00100450)}, 1, "bc0t 0x00100450"},
    Vector{
        0x70221800, O::MADD, {g(3), g(1, 32), g(2, 32)}, 3, "madd r3, r1, r2"},
    Vector{0x70201804, O::PLZCW, {g(3), g(1)}, 2, "plzcw r3, r1"},
    Vector{0x70001830, O::PMFHL_LW, {g(3, 128)}, 1, "pmfhl.lw r3"},
    Vector{0x002203f4,
           O::TEQ,
           {g(1), g(2), u(15, 10)},
           3,
           "teq r1, r2, 0x0000000f"},
};
constexpr std::array serial_opcodes{
    O::LUI, O::ADDIU, O::ORI, O::LW, O::ANDI, O::BEQ, O::SLL,
    O::SB,  O::LB,    O::BNE, O::JR, O::OR,   O::JAL, O::SYSCALL,
};
std::vector<std::byte> fixture_bytes() {
  const char *path = std::getenv("REEMOTION_TEST_EE_STUB_BYTES");
  REQUIRE_MESSAGE((path != nullptr && *path != '\0'),
                  "REEMOTION_TEST_EE_STUB_BYTES is required");
  std::ifstream stream(path, std::ios::binary | std::ios::ate);
  REQUIRE_MESSAGE(stream.is_open(), "EE stub bytes must be readable");
  const auto size = stream.tellg();
  REQUIRE(size > 0);
  REQUIRE(size <= 1024 * 1024);
  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  stream.seekg(0);
  stream.read(reinterpret_cast<char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  REQUIRE(stream.gcount() == static_cast<std::streamsize>(bytes.size()));
  return bytes;
}
void check_vector(const DecodedInstruction &actual, const Vector &expected,
                  std::uint32_t pc) {
  CHECK(actual.pc == pc);
  CHECK(actual.word == expected.word);
  CHECK(actual.opcode == expected.opcode);
  CHECK(actual.operand_count == expected.count);
  for (std::size_t i = 0; i < expected.operands.size(); ++i) {
    CHECK(actual.operands[i].kind == expected.operands[i].kind);
    CHECK(actual.operands[i].bank == expected.operands[i].bank);
    CHECK(actual.operands[i].index == expected.operands[i].index);
    CHECK(actual.operands[i].width == expected.operands[i].width);
    CHECK(actual.operands[i].value == expected.operands[i].value);
    CHECK(actual.operands[i].lane_mask == expected.operands[i].lane_mask);
  }
  CHECK(format_ee_instruction(actual) == expected.text);
}
} // namespace

TEST_CASE("Unary macro destinations and rotated read masks are canonical") {
  for (unsigned raw = 0; raw < 32; ++raw)
    for (unsigned index : {0u, 15u}) {
      auto d = decode_ee_word(
          0x4a000032 | (raw << 6) | (index << 11) | (index << 16), 0);
      REQUIRE(d);
      CHECK(d->opcode == O::VIADDI);
      CHECK(d->operands[0] == vi(index));
      CHECK(d->operands[1] == vi(index));
      CHECK(d->operands[2].width == 5);
      CHECK(d->operands[2].value ==
            static_cast<std::uint64_t>(static_cast<std::int64_t>(raw) -
                                       ((raw & 16) ? 32 : 0)));
    }
  for (auto word : {0x4a100032u, 0x4a008032u, 0x4a200032u, 0x4a1083fcu,
                    0x4a8003fcu, 0x4a10837cu, 0x4a10837eu, 0x4a10037fu,
                    0x4a0083fdu, 0x4a1003feu, 0x4a0083feu, 0x4a000c3cu,
                    0x4a000c3du, 0x4a01043eu, 0x4a80043fu, 0x4a0001ffu}) {
    auto d = decode_ee_word(word, 0);
    REQUIRE_FALSE(d);
    CHECK(d.error().kind == DecodeErrorKind::reserved_encoding);
  }
  for (auto word : {0x4a0003fcu, 0x4a00043eu, 0x4a00043fu})
    for (unsigned lane = 0; lane < 4; ++lane) {
      auto d = decode_ee_word(word | (31u << 11) | (lane << 21), 0);
      REQUIRE(d);
      const unsigned source = word == 0x4a0003fc ? 1 : 0;
      CHECK(d->operands[source] == scalar_vf(31, lane));
      CHECK(d->operands[source + 1] == component(lane));
    }
  for (const auto &v : vectors) {
    if (!ee_is_vu_unary_macro(v.opcode))
      continue;
    for (unsigned mask_value = 0; mask_value < 16; ++mask_value)
      for (unsigned index : {0u, 31u}) {
        const auto word = (v.word & 0xfe0007ff) | (mask_value << 21) |
                          (index << 16) | (index << 11);
        auto d = decode_ee_word(word, 0);
        REQUIRE(d);
        CHECK(d->opcode == v.opcode);
        CHECK(d->operand_count == 3);
        CHECK(d->operands[0] == vf(index, mask_value));
        const auto read_mask =
            v.opcode == O::VMR32 ? ((mask_value >> 1) | (mask_value << 3)) & 15
                                 : mask_value;
        CHECK(d->operands[1] == vf(index, read_mask));
        CHECK(d->operands[2] == mask(mask_value));
        CHECK(ee_is_vu_macro(d->opcode));
        CHECK_FALSE(ee_has_delay_slot(d->opcode));
      }
  }
  for (auto word : {0x4bc20afeu, 0x4bc208eeu})
    for (unsigned m = 0; m < 16; ++m) {
      auto d = decode_ee_word((word & ~0x01e00000u) | (m << 21), 0);
      if (m == 14)
        REQUIRE(d);
      else {
        REQUIRE_FALSE(d);
        CHECK(d.error().kind == DecodeErrorKind::reserved_encoding);
      }
    }
  for (unsigned bit = 11; bit < 25; ++bit) {
    auto d = decode_ee_word(0x4a0002ff | (1u << bit), 0);
    REQUIRE_FALSE(d);
    CHECK(d.error().kind == DecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("Q macro components and fixed fields retain architectural IDs") {
  CHECK(static_cast<std::uint32_t>(O::VDIV) == 0x0100006c);
  CHECK(static_cast<std::uint32_t>(O::VMULQ) == 0x0100006d);
  CHECK(static_cast<std::uint32_t>(O::VWAITQ) == 0x0100006e);
  CHECK(ee_vu_macro_base(O::VMULQ) == O::VMUL);
  CHECK(ee_vu_macro_component(O::VMULQ) == 6);
  for (auto extension : {0x3bcu, 0x3beu})
    for (unsigned fs : {0u, 31u})
      for (unsigned ft : {0u, 31u})
        for (unsigned fsf = 0; fsf < 4; ++fsf)
          for (unsigned ftf = 0; ftf < 4; ++ftf) {
            auto d = decode_ee_word(0x4a000000 | extension | (fs << 11) |
                                        (ft << 16) | (fsf << 21) | (ftf << 23),
                                    0);
            REQUIRE(d);
            CHECK(d->opcode == (extension == 0x3bc ? O::VDIV : O::VRSQRT));
            CHECK(ee_is_vu_q_macro(d->opcode));
            CHECK(ee_is_vu_macro(d->opcode));
            CHECK_FALSE(ee_has_delay_slot(d->opcode));
            CHECK(d->operand_count == 4);
            CHECK(d->operands[0] == scalar_vf(fs, fsf));
            CHECK(d->operands[1] == component(fsf));
            CHECK(d->operands[2] == scalar_vf(ft, ftf));
            CHECK(d->operands[3] == component(ftf));
          }
  for (unsigned ft : {0u, 31u})
    for (unsigned lane = 0; lane < 4; ++lane) {
      const auto word = 0x4a0003bd | (ft << 16) | (lane << 23);
      auto d = decode_ee_word(word, 0);
      REQUIRE(d);
      CHECK(d->operand_count == 2);
      CHECK(d->operands[0] == scalar_vf(ft, lane));
      CHECK(d->operands[1] == component(lane));
      for (unsigned bit = 11; bit <= 22; ++bit) {
        if (bit >= 16 && bit <= 20)
          continue;
        auto bad = decode_ee_word(word | (1u << bit), 0);
        REQUIRE_FALSE(bad);
        CHECK(bad.error().kind == DecodeErrorKind::reserved_encoding);
      }
    }
  for (unsigned bit = 11; bit < 25; ++bit) {
    auto bad = decode_ee_word(0x4a0003bf | (1u << bit), 0);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().kind == DecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("Scalar macros expose I/Q and reject nonzero fixed ft") {
  // Scalar macro ft is fixed zero; masks and VF31 remain independently valid.
  for (auto word :
       {0x4be008dcu, 0x4be008ddu, 0x4be008deu, 0x4be008dfu, 0x4be008e0u,
        0x4be008e1u, 0x4be008e2u, 0x4be008e3u, 0x4be008e4u, 0x4be008e5u,
        0x4be008e6u, 0x4be008e7u, 0x4be009fcu, 0x4be009feu, 0x4be00a3cu,
        0x4be00a3du, 0x4be00a3eu, 0x4be00a3fu, 0x4be00a7cu, 0x4be00a7du,
        0x4be00a7eu, 0x4be00a7fu}) {
    for (unsigned lanes = 0; lanes < 16; ++lanes) {
      const auto encoded = (word & ~0x01e0f800u) | (lanes << 21) | (31u << 11);
      const auto decoded = decode_ee_word(encoded, 0x1000);
      REQUIRE(decoded);
      CHECK(ee_is_vu_macro(decoded->opcode));
      CHECK(ee_vu_macro_component(decoded->opcode) >= 5);
      const bool acc = ee_is_vu_acc_macro(decoded->opcode);
      CHECK(decoded->operands[acc ? 0 : 1] == vf(31, lanes));
      CHECK(decoded->operands[acc ? 1 : 2] ==
            cc(ee_vu_macro_component(decoded->opcode) == 5 ? 21 : 22));
      CHECK(decoded->operands[acc ? 2 : 3] == mask(lanes));
      const auto invalid = decode_ee_word(encoded | (1u << 16), 0x1000);
      REQUIRE_FALSE(invalid);
      CHECK(invalid.error().kind == DecodeErrorKind::reserved_encoding);
    }
  }
}

TEST_CASE("VCALLMS retains Imm15 and checks its fixed destination bits") {
  auto decoded = decode_ee_word(0x4a1ffff8, 0x1000);
  REQUIRE(decoded);
  CHECK(decoded->opcode == O::VCALLMS);
  CHECK(decoded->operands[0].value == 0x7fff);
  CHECK(decoded->operands[0].width == 15);
  CHECK_FALSE(ee_has_delay_slot(decoded->opcode));
  CHECK(static_cast<std::uint32_t>(decoded->opcode) == 0x01000099);
  auto reserved = decode_ee_word(0x4a200038, 0x1000);
  REQUIRE_FALSE(reserved);
  CHECK(reserved.error().kind == DecodeErrorKind::reserved_encoding);
  const auto from_register = decode_ee_word(0x4a00d839, 0x1000);
  REQUIRE(from_register);
  CHECK(from_register->opcode == O::VCALLMSR);
  CHECK(from_register->operands[0] == cc(27));
  CHECK(static_cast<std::uint32_t>(from_register->opcode) == 0x0100009a);
  for (const auto bad : {0x4a0006f9U, 0x4a00d879U}) {
    const auto invalid = decode_ee_word(bad, 0x1000);
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().kind == DecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("PS2DEV assembly stub words and operands") {
  const auto bytes = fixture_bytes();
  REQUIRE(bytes.size() == vectors.size() * 4);
  for (std::size_t i = 0; i < vectors.size(); ++i) {
    CAPTURE(i);
    const auto pc = 0x00100000U + static_cast<std::uint32_t>(i * 4);
    const auto decoded =
        decode_ee_bytes(std::span(bytes).subspan(i * 4, 4), pc);
    REQUIRE(decoded);
    check_vector(*decoded, vectors[i], pc);
  }
}
TEST_CASE(
    "Vector and integer macro families retain boundaries and fixed bits") {
  for (const auto function : {0x28u, 0x29u, 0x2au, 0x2bu, 0x2du, 0x2fu})
    for (unsigned lanes = 0; lanes < 16; ++lanes) {
      auto decoded = decode_ee_word(
          (0x4a1ffff0U & ~63U) | function | (lanes << 21), 0x1000);
      REQUIRE(decoded);
      CHECK(ee_is_vu_vector_macro(decoded->opcode));
      CHECK(ee_is_vu_macro(decoded->opcode));
      CHECK(decoded->operands[0] == vf(31, lanes));
      CHECK(decoded->operands[1] == vf(31, lanes));
      CHECK(decoded->operands[2] == vf(31, lanes));
      CHECK(decoded->operands[3] == mask(lanes));
      CHECK_FALSE(ee_has_delay_slot(decoded->opcode));
    }
  for (const auto function : {0x31u, 0x34u, 0x35u}) {
    auto valid = decode_ee_word(0x4a0f7bc0U | function, 0);
    REQUIRE(valid);
    CHECK(ee_is_vu_integer_macro(valid->opcode));
    CHECK(valid->operands[0] == vi(15));
    CHECK(valid->operands[1] == vi(15));
    CHECK(valid->operands[2] == vi(15));
    for (auto fixed : {1u << 21, 1u << 20, 1u << 15, 1u << 10}) {
      const auto invalid = decode_ee_word(0x4a000000U | function | fixed, 0);
      REQUIRE_FALSE(invalid);
      CHECK(invalid.error().kind == DecodeErrorKind::reserved_encoding);
    }
  }
  const auto invalid_outer = decode_ee_word(0x4be208ee, 0);
  REQUIRE_FALSE(invalid_outer);
  CHECK(invalid_outer.error().kind == DecodeErrorKind::reserved_encoding);
  const auto conversion = decode_ee_word(0x4be2093c, 0);
  REQUIRE(conversion);
  CHECK(conversion->opcode == O::VITOF0);
  CHECK(static_cast<std::uint32_t>(O::VADD) == 0x0100009c);
  CHECK(static_cast<std::uint32_t>(O::VIOR) == 0x010000a2);
}

TEST_CASE("Literal EE vectors and stable opcode IDs") {
  CHECK(static_cast<unsigned>(RegisterBank::ee_fpr) == 4);
  for (std::size_t i = 0; i < vectors.size(); ++i) {
    const auto pc = 0x00100000U + static_cast<std::uint32_t>(i * 4);
    const auto decoded = decode_ee_word(vectors[i].word, pc);
    REQUIRE(decoded);
    check_vector(*decoded, vectors[i], pc);
  }
  constexpr std::array<std::uint32_t, 13> ids{
      0x01000035, 0x01000003, 0x0100004c, 0x01000036, 0x01000006,
      0x0100000b, 0x01000055, 0x01000050, 0x0100002d, 0x01000011,
      0x0100002c, 0x0100004b, 0x0100002a,
  };
  for (std::size_t i = 0; i < ids.size(); ++i)
    CHECK(static_cast<std::uint32_t>(serial_opcodes[i]) == ids[i]);
  CHECK(static_cast<std::uint32_t>(O::SYSCALL) == 0x0100006a);
}

TEST_CASE("ACC opcode extension is not a VF destination") {
  for (auto extension : {0x2bcu, 0x2fcu, 0x2beu, 0x2bdu, 0x2fdu})
    for (unsigned lanes = 0; lanes < 16; ++lanes)
      for (unsigned source : {0u, 31u}) {
        const auto word = 0x4a000000u | (lanes << 21) | (31u << 16) |
                          (source << 11) | extension;
        auto decoded = decode_ee_word(word, 0x1000);
        REQUIRE(decoded);
        CHECK(ee_is_vu_acc_macro(decoded->opcode));
        CHECK(ee_is_vu_macro(decoded->opcode));
        CHECK_FALSE(ee_is_vu_vector_macro(decoded->opcode));
        CHECK(decoded->operand_count == 3);
        CHECK(decoded->operands[0] == vf(source, lanes));
        CHECK(decoded->operands[1] == vf(31, lanes));
        CHECK(decoded->operands[2] == mask(lanes));
        CHECK(decoded->operands[3] == Operand{});
        CHECK_FALSE(ee_has_delay_slot(decoded->opcode));
      }
  CHECK(static_cast<std::uint32_t>(O::VMADD) == 0x010000a3);
  CHECK(static_cast<std::uint32_t>(O::VMSUBA) == 0x010000a9);
}

TEST_CASE(
    "SYSCALL retains every code20 bit without decoding a service selector") {
  // Register-shaped fields in this encoding are all part of the unsigned code.
  for (unsigned bit = 0; bit < 20; ++bit) {
    const auto code = 1U << bit;
    const auto word = (code << 6) | 0x0cU;
    const auto decoded = decode_ee_word(word, 0xfffffffc);
    REQUIRE(decoded);
    CHECK(decoded->opcode == O::SYSCALL);
    CHECK(decoded->pc == 0xfffffffc);
    CHECK(decoded->word == word);
    CHECK(decoded->operand_count == 1);
    CHECK(decoded->operands[0] == u(code, 20));
    CHECK(decoded->operands[1] == Operand{});
    CHECK(decoded->operands[2] == Operand{});
    std::array<std::byte, 4> bytes{};
    for (unsigned i = 0; i < 4; ++i)
      bytes[i] = std::byte((word >> (8 * i)) & 255);
    const auto from_bytes = decode_ee_bytes(bytes, 0xfffffffc);
    REQUIRE(from_bytes);
    CHECK(from_bytes->word == word);
    CHECK(from_bytes->operands == decoded->operands);
  }
  // Unimplemented COP1/COP2 encodings remain coverage gaps.
  for (const auto word : {0x46200000U, 0x4a000033U}) {
    const auto decoded = decode_ee_word(word, 0);
    REQUIRE_FALSE(decoded);
    CHECK(decoded.error().kind == DecodeErrorKind::unsupported_encoding);
  }
}

TEST_CASE("EE register and immediate boundaries") {
  constexpr std::array vector_bases{O::VADDX, O::VSUBX,  O::VMADDX, O::VMSUBX,
                                    O::VMAXX, O::VMINIX, O::VMULX};
  constexpr std::array acc_bases{O::VADDAX, O::VSUBAX, O::VMADDAX, O::VMSUBAX,
                                 O::VMULAX};
  constexpr std::array extensions{0x3cu, 0x7cu, 0xbcu, 0xfcu, 0x1bcu};
  for (unsigned group = 0; group < 12; ++group)
    for (unsigned component = 0; component < 4; ++component)
      for (unsigned lanes = 0; lanes < 16; ++lanes) {
        const bool acc = group >= 7;
        const auto code =
            acc ? extensions[group - 7] : (group * 4 | (31u << 6));
        const auto word =
            0x4a000000u | (lanes << 21) | (31u << 16) | code | component;
        const auto expected = static_cast<O>(
            static_cast<std::uint32_t>(acc ? acc_bases[group - 7]
                                           : vector_bases[group]) +
            component);
        auto decoded = decode_ee_word(word, 0x1000);
        REQUIRE(decoded);
        CHECK(decoded->opcode == expected);
        CHECK(ee_vu_macro_component(expected) == component);
        CHECK(ee_is_vu_acc_macro(expected) == acc);
        CHECK(ee_is_vu_vector_macro(expected) == !acc);
        CHECK(decoded->operands[acc ? 0 : 1] == vf(0, lanes));
        CHECK(decoded->operands[acc ? 1 : 2] == vf(31, 8u >> component));
        CHECK(decoded->operands[acc ? 2 : 3] == mask(lanes));
        CHECK_FALSE(ee_has_delay_slot(expected));
      }
  constexpr std::array<std::uint32_t, 4> encodings{0, 0x7fff, 0x8000, 0xffff};
  constexpr std::array<std::uint64_t, 4> signed_bits{
      0,
      32767,
      0xffffffffffff8000ULL,
      0xffffffffffffffffULL,
  };
  for (std::uint32_t index = 0; index < 32; ++index) {
    for (std::size_t i = 0; i < encodings.size(); ++i) {
      const auto regs = (index << 21) | ((31U - index) << 16);
      for (const auto prefix : {0x24000000U, 0x80000000U, 0x8c000000U,
                                0xa0000000U, 0xac000000U, 0x28000000U}) {
        const auto decoded = decode_ee_word(prefix | regs | encodings[i], 0);
        REQUIRE(decoded);
        CHECK(decoded->operands[0].index == 31U - index);
        CHECK(decoded->operands[1].index == index);
        CHECK(decoded->operands[2] == s(signed_bits[i]));
      }
      for (const auto prefix : {0x30000000U, 0x34000000U}) {
        const auto decoded = decode_ee_word(prefix | regs | encodings[i], 0);
        REQUIRE(decoded);
        CHECK(decoded->operands[0] ==
              g(static_cast<std::uint8_t>(31U - index)));
        CHECK(decoded->operands[1] == g(static_cast<std::uint8_t>(index)));
        CHECK(decoded->operands[2] == u(encodings[i]));
      }
      const auto lui =
          decode_ee_word(0x3c000000U | (index << 16) | encodings[i], 0);
      REQUIRE(lui);
      CHECK(lui->operands[0] == g(static_cast<std::uint8_t>(index)));
      CHECK(lui->operands[1] == u(encodings[i]));
    }
    for (std::uint32_t shift = 0; shift < 32; ++shift) {
      const auto decoded = decode_ee_word(
          (index << 16) | ((31U - index) << 11) | (shift << 6), 0);
      REQUIRE(decoded);
      CHECK(decoded->operands[0] == g(static_cast<std::uint8_t>(31U - index)));
      CHECK(decoded->operands[1] == g(static_cast<std::uint8_t>(index), 32));
      CHECK(decoded->operands[2] == u(shift, 5));
    }
    const auto jr = decode_ee_word((index << 21) | 8U, 0);
    REQUIRE(jr);
    CHECK(jr->operand_count == 1);
    CHECK(jr->operands[0] == g(static_cast<std::uint8_t>(index)));
    for (std::uint32_t destination = 0; destination < 32; ++destination) {
      const auto decoded = decode_ee_word(
          (index << 21) | ((31U - index) << 16) | (destination << 11) | 0x25U,
          0);
      REQUIRE(decoded);
      CHECK(decoded->operands[0] == g(static_cast<std::uint8_t>(destination)));
      CHECK(decoded->operands[1] == g(static_cast<std::uint8_t>(index)));
      CHECK(decoded->operands[2] == g(static_cast<std::uint8_t>(31U - index)));
    }
  }
}

TEST_CASE("EE direct target calculations use guest PC and wraparound") {
  struct TargetVector {
    std::uint32_t word, pc, expected;
  };
  constexpr std::array cases{
      TargetVector{0x10000000, 0x00100000, 0x00100004},
      TargetVector{0x10007fff, 0, 0x00020000},
      TargetVector{0x10008000, 0, 0xfffe0004},
      TargetVector{0x1400ffff, 0, 0},
      TargetVector{0x1400fffe, 0, 0xfffffffc},
      TargetVector{0x10000000, 0xfffffffc, 0},
      TargetVector{0x10000001, 0xfffffffc, 4},
      TargetVector{0x1400ffff, 0xfffffffc, 0xfffffffc},
      TargetVector{0x0c040000, 0, 0x00100000},
      TargetVector{0x0c040000, 0x0ffffffc, 0x10100000},
      TargetVector{0x0fffffff, 0x8ffffff8, 0x8ffffffc},
      TargetVector{0x0fffffff, 0x8ffffffc, 0x9ffffffc},
      TargetVector{0x0c000000, 0xfffffffc, 0},
  };
  for (const auto &item : cases) {
    const auto decoded = decode_ee_word(item.word, item.pc);
    REQUIRE(decoded);
    const auto at = decoded->opcode == O::JAL ? 0 : 2;
    CHECK(decoded->operands[at] == t(item.expected));
  }
}

TEST_CASE("EE byte decoding is little endian and rejects incomplete or "
          "unaligned input") {
  const std::array bytes{std::byte{0x00}, std::byte{0x80}, std::byte{0x83},
                         std::byte{0x24}, std::byte{0xff}};
  const auto decoded = decode_ee_bytes(bytes, 0x100004);
  REQUIRE(decoded);
  CHECK(decoded->word == 0x24838000);
  CHECK(decoded->operands[2] == s(0xffffffffffff8000ULL));
  for (std::size_t size = 0; size < 4; ++size) {
    const auto result = decode_ee_bytes(std::span(bytes).first(size), 0);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == DecodeErrorKind::truncated_input);
  }
  for (const auto pc : {1U, 2U, 3U, 0xffffffffU}) {
    const auto result = decode_ee_word(0x24838000, pc);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == DecodeErrorKind::unaligned_pc);
    CHECK(result.error().pc == pc);
    CHECK(result.error().word == 0x24838000);
    const auto from_bytes = decode_ee_bytes(bytes, pc);
    REQUIRE_FALSE(from_bytes);
    CHECK(from_bytes.error().kind == DecodeErrorKind::unaligned_pc);
  }
}

TEST_CASE(
    "EE fixed fields and unsupported encodings have distinct diagnostics") {
  struct FixedField {
    std::uint32_t word;
    unsigned first, last;
  };
  constexpr std::array fields{
      FixedField{0, 21, 25},          FixedField{0x03e00008, 6, 20},
      FixedField{0x02d7a825, 6, 10},  FixedField{0x3c028000, 21, 25},
      FixedField{0x0340f809, 6, 10},  FixedField{0x0340f809, 16, 20},
      FixedField{0x0000000f, 11, 25}, FixedField{0x401a7800, 0, 10},
      FixedField{0x409a8000, 0, 10},  FixedField{0x42000002, 6, 20},
  };
  for (const auto &field : fields) {
    for (unsigned bit = field.first; bit <= field.last; ++bit) {
      const auto word = field.word | (1U << bit);
      const auto result = decode_ee_word(word, 0x100000);
      REQUIRE_FALSE(result);
      CHECK(result.error().kind == DecodeErrorKind::reserved_encoding);
      CHECK(result.error().word == word);
      CHECK(result.error().pc == 0x100000);
      CHECK(decode_error_name(result.error().kind) == "reserved_encoding");
    }
  }
  // Uncovered COP1/COP2 and unknown words stay unclassified.
  for (const auto word : {0x46200000U, 0x46000008U, 0x48000000U, 0x4fffffffU}) {
    const auto result = decode_ee_word(word, 0);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == DecodeErrorKind::unsupported_encoding);
    CHECK(result.error().word == word);
    CHECK(decode_error_name(result.error().kind) == "unsupported_encoding");
  }
}

TEST_CASE("Real PS2DEV serial decoder covers all candidate words") {
  const char *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE_MESSAGE((path != nullptr && *path != '\0'),
                  "REEMOTION_TEST_ELF is required");
  const auto image = reemotion::aot::read_ps2_elf(path);
  REQUIRE(image);
  REQUIRE_FALSE(image->code_candidates().empty());
  std::set<O> found;
  bool entry_found = false;
  for (const auto &candidate : image->code_candidates()) {
    REQUIRE(candidate.size % 4 == 0);
    const auto bytes =
        image->file_bytes().subspan(candidate.offset, candidate.size);
    for (std::size_t offset = 0; offset < bytes.size(); offset += 4) {
      const auto pc =
          candidate.guest_address + static_cast<std::uint32_t>(offset);
      const auto decoded = decode_ee_bytes(bytes.subspan(offset, 4), pc);
      INFO("Guest PC: ", pc);
      REQUIRE(decoded);
      CHECK(decoded->pc == pc);
      CHECK_FALSE(format_ee_instruction(*decoded).empty());
      found.insert(decoded->opcode);
      entry_found |= pc == image->header().entry;
    }
  }
  CHECK(entry_found);
  CHECK(found == std::set<O>(serial_opcodes.begin(), serial_opcodes.end()));
}

TEST_CASE("EE COP0 banks and synchronization subtype bits are preserved") {
  for (unsigned index = 0; index < 32; ++index) {
    for (const auto prefix : {0x40000000U, 0x40800000U}) {
      const auto decoded =
          decode_ee_word(prefix | (31U << 16) | (index << 11), 0xbfc00000);
      REQUIRE(decoded);
      CHECK(decoded->operands[1] == c(index));
      CHECK(decoded->operands[0] == g(31, prefix == 0x40000000U ? 64 : 32));
    }
    const auto sync = decode_ee_word(0x0fU | (index << 6), 0);
    REQUIRE(sync);
    CHECK(sync->opcode == ((index & 16) ? O::SYNC_P : O::SYNC_L));
    CHECK(sync->operands[0] == u(index, 5));
    const auto actual = decode_ee_word(0xbfe08000U | (index << 16), 0);
    REQUIRE(actual);
    CHECK(actual->operands[0] == u(index, 5));
    CHECK(actual->operands[1] == g(31));
    CHECK(actual->operands[2] == s(0xffffffffffff8000ULL));
  }
  const auto backwards = decode_ee_word(0x0440ffff, 0xfffffffc);
  REQUIRE(backwards);
  CHECK(backwards->operands[1] == t(0xfffffffc));
  const auto forward = decode_ee_word(0x04400001, 0xfffffffc);
  REQUIRE(forward);
  CHECK(forward->operands[1] == t(4));
  const auto jalr = decode_ee_word(0x03fff809U & ~(31U << 16), 0);
  REQUIRE(jalr);
  CHECK(jalr->operands[0] == g(31));
  CHECK(jalr->operands[1] ==
        g(31)); // Restricted execution sequence, syntactically decodable.
  CHECK(static_cast<std::uint32_t>(O::TLBWI) == 0x01000071);
  for (const auto prefix : {0x40000000U, 0x40800000U}) {
    for (const auto selector : {0xc002U, 0xc003U, 0xc004U, 0xc005U, 0xc006U,
                                0xc007U, 0xc801U, 0xc803U}) {
      const auto debug = decode_ee_word(prefix | selector, 0);
      REQUIRE_FALSE(debug);
      CHECK(debug.error().kind == DecodeErrorKind::unsupported_encoding);
    }
  }
}

TEST_CASE("EE register restores and COP0 controls check fixed fields") {
  for (const auto word : {0x00600011U, 0x70600011U, 0x70600013U, 0x00600029U}) {
    for (const auto bit : {6, 11, 16}) {
      const auto bad = decode_ee_word(word | (1U << bit), 0);
      REQUIRE_FALSE(bad);
      CHECK(bad.error().kind == DecodeErrorKind::reserved_encoding);
    }
  }
  for (const auto word : {0x42000018U, 0x42000038U, 0x42000039U}) {
    const auto decoded = decode_ee_word(word, 0);
    REQUIRE(decoded);
    CHECK_FALSE(ee_has_delay_slot(decoded->opcode));
    for (unsigned bit = 6; bit <= 20; ++bit) {
      const auto bad = decode_ee_word(word | (1U << bit), 0);
      REQUIRE_FALSE(bad);
      CHECK(bad.error().kind == DecodeErrorKind::reserved_encoding);
    }
  }
}

TEST_CASE("COP2 transfers preserve interlock and vector masks") {
  for (const auto word : {0xd8bf8000U, 0xf8bf8000U}) {
    const auto decoded = decode_ee_word(word, 0x8000);
    REQUIRE(decoded);
    CHECK(decoded->opcode == (word == 0xd8bf8000U ? O::LQC2 : O::SQC2));
    CHECK(decoded->operands[0] == vf(31, 15));
    CHECK(decoded->operands[1] == g(5, 64));
    CHECK(decoded->operands[2] == s(-32768));
    CHECK(format_ee_instruction(*decoded) == (word == 0xd8bf8000U
                                                  ? "lqc2 vf31, -32768(r5)"
                                                  : "sqc2 vf31, -32768(r5)"));
  }
  for (unsigned n = 0; n < 32; ++n)
    for (unsigned i = 0; i < 2; ++i) {
      const auto decoded =
          decode_ee_word(0x48400000U | (31U << 16) | (n << 11) | i, 0x8000);
      REQUIRE(decoded);
      CHECK(decoded->operands[1] == cc(n));
      CHECK(decoded->operands[2] == u(i, 1));
    }
  for (unsigned lanes = 0; lanes < 16; ++lanes) {
    const auto decoded = decode_ee_word(0x4a00006cU | (lanes << 21), 0x8000);
    REQUIRE(decoded);
    CHECK(decoded->operands[0] == vf(1, lanes));
    CHECK(decoded->operands[3] == mask(lanes));
  }
  for (auto word : {0x4842e002U, 0x48a30802U, 0x4a1003ffU, 0x4a10037dU,
                    0x44c20800U, 0x46010058U}) {
    const auto decoded = decode_ee_word(word, 0x8000);
    REQUIRE_FALSE(decoded);
    CHECK(decoded.error().kind == DecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("COP1 fixed fields, register boundaries and single condition code") {
  for (unsigned source : {0U, 31U})
    for (unsigned destination : {0U, 31U}) {
      const auto add = decode_ee_word(
          0x46000000U | (source << 11) | (31U << 16) | (destination << 6), 0);
      REQUIRE(add);
      CHECK(add->operands[0] == f(destination));
      CHECK(add->operands[1] == f(source));
      CHECK(add->operands[2] == f(31));
      const auto root =
          decode_ee_word(0x46000004U | (source << 16) | (destination << 6), 0);
      REQUIRE(root);
      CHECK(root->operands[1] == f(source));
    }
  for (auto bad : {0x46010005U, 0x46010006U, 0x46010007U, 0x46010024U,
                   0x46810020U, 0x46000804U, 0x46000070U, 0x46000072U,
                   0x46000074U, 0x46000076U, 0x46000058U, 0x46000059U,
                   0x4600005aU, 0x4600005eU, 0x4600005fU, 0x45040000U}) {
    auto decoded = decode_ee_word(bad, 0);
    REQUIRE_FALSE(decoded);
    CHECK(decoded.error().kind == DecodeErrorKind::reserved_encoding);
  }
  for (auto word : {0x45000001U, 0x45010001U, 0x45020001U, 0x45030001U}) {
    auto decoded = decode_ee_word(word, 0xfffffffc);
    REQUIRE(decoded);
    CHECK(decoded->operands[0] == t(4));
    CHECK(ee_has_delay_slot(decoded->opcode));
    CHECK(ee_is_cop1(decoded->opcode));
    CHECK(ee_annuls_delay_slot(decoded->opcode) == bool(word & 0x20000));
    decoded = decode_ee_word((word & 0xffff0000) | 0x8000, 0);
    REQUIRE(decoded);
    CHECK(decoded->operands[0] == t(0xfffe0004));
  }
  CHECK(static_cast<std::uint32_t>(O::ADD_S) == 0x01000002);
  CHECK(static_cast<std::uint32_t>(O::ADDA_S) == 0x0100008c);
  CHECK(static_cast<std::uint32_t>(O::MIN_S) == 0x01000098);
}

TEST_CASE("SDL EE extension encoding boundaries and stable IDs") {
  CHECK(static_cast<unsigned>(O::BC0F) == 0x01000007);
  CHECK(static_cast<unsigned>(O::BC0T) == 0x01000008);
  CHECK(static_cast<unsigned>(O::MADD) == 0x0100003b);
  CHECK(static_cast<unsigned>(O::PLZCW) == 0x0100004d);
  CHECK(static_cast<unsigned>(O::PMFHL_LW) == 0x0100004e);
  CHECK(static_cast<unsigned>(O::TEQ) == 0x0100006b);
  for (auto word : {0x70000040U, 0x70010004U, 0x70000044U, 0x70200030U,
                    0x70010030U, 0x41040000U}) {
    auto result = decode_ee_word(word, 0);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == DecodeErrorKind::reserved_encoding);
  }
  for (auto word : {0x7000000cU}) {
    auto result = decode_ee_word(word, 0);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == DecodeErrorKind::unsupported_encoding);
  }
  for (unsigned code : {0u, 1u, 1023u}) {
    auto decoded = decode_ee_word(0x03fe0034U | (code << 6), 0);
    REQUIRE(decoded);
    CHECK(decoded->operands[0] == g(31));
    CHECK(decoded->operands[1] == g(30));
    CHECK(decoded->operands[2] == u(code, 10));
  }
  auto wrapped = decode_ee_word(0x41000001U, 0xfffffffc);
  REQUIRE(wrapped);
  CHECK(wrapped->operands[0] == t(4));
  CHECK(ee_has_delay_slot(O::BC0F));
  CHECK(ee_has_delay_slot(O::BC0T));
  CHECK_FALSE(ee_has_delay_slot(O::TEQ));
}

TEST_CASE("Scalar completion literal encodings operands and stable IDs") {
  const Vector cases[]{
      {0x01095020, O::ADD, {g(10), g(8, 32), g(9, 32)}, 3, "add r10, r8, r9"},
      {0x01095022, O::SUB, {g(10), g(8, 32), g(9, 32)}, 3, "sub r10, r8, r9"},
      {0x0109502c, O::DADD, {g(10), g(8), g(9)}, 3, "dadd r10, r8, r9"},
      {0x610affff,
       O::DADDI,
       {g(10), g(8), s(UINT64_MAX)},
       3,
       "daddi r10, r8, -1"},
      {0x0109502e, O::DSUB, {g(10), g(8), g(9)}, 3, "dsub r10, r8, r9"},
      {0x0510ffff,
       O::BLTZAL,
       {g(8), t(0xfffffffc)},
       2,
       "bltzal r8, 0xfffffffc"},
      {0x0502ffff, O::BLTZL, {g(8), t(0xfffffffc)}, 2, "bltzl r8, 0xfffffffc"},
      {0x0503ffff, O::BGEZL, {g(8), t(0xfffffffc)}, 2, "bgezl r8, 0xfffffffc"},
      {0x0512ffff,
       O::BLTZALL,
       {g(8), t(0xfffffffc)},
       2,
       "bltzall r8, 0xfffffffc"},
      {0x0513ffff,
       O::BGEZALL,
       {g(8), t(0xfffffffc)},
       2,
       "bgezall r8, 0xfffffffc"},
      {0x5900ffff, O::BLEZL, {g(8), t(0xfffffffc)}, 2, "blezl r8, 0xfffffffc"},
      {0x5d00ffff, O::BGTZL, {g(8), t(0xfffffffc)}, 2, "bgtzl r8, 0xfffffffc"},
      {0x4102ffff, O::BC0FL, {t(0xfffffffc)}, 1, "bc0fl 0xfffffffc"},
      {0x4103ffff, O::BC0TL, {t(0xfffffffc)}, 1, "bc0tl 0xfffffffc"},
      {0x01095570,
       O::TGE,
       {g(8), g(9), u(0x155, 10)},
       3,
       "tge r8, r9, 0x00000155"},
      {0x01095571,
       O::TGEU,
       {g(8), g(9), u(0x155, 10)},
       3,
       "tgeu r8, r9, 0x00000155"},
      {0x01095572,
       O::TLT,
       {g(8), g(9), u(0x155, 10)},
       3,
       "tlt r8, r9, 0x00000155"},
      {0x01095573,
       O::TLTU,
       {g(8), g(9), u(0x155, 10)},
       3,
       "tltu r8, r9, 0x00000155"},
      {0x01095576,
       O::TNE,
       {g(8), g(9), u(0x155, 10)},
       3,
       "tne r8, r9, 0x00000155"},
      {0x0508ffff, O::TGEI, {g(8), s(UINT64_MAX)}, 2, "tgei r8, -1"},
      {0x0509ffff, O::TGEIU, {g(8), s(UINT64_MAX)}, 2, "tgeiu r8, -1"},
      {0x050affff, O::TLTI, {g(8), s(UINT64_MAX)}, 2, "tlti r8, -1"},
      {0x050bffff, O::TLTIU, {g(8), s(UINT64_MAX)}, 2, "tltiu r8, -1"},
      {0x050cffff, O::TEQI, {g(8), s(UINT64_MAX)}, 2, "teqi r8, -1"},
      {0x050effff, O::TNEI, {g(8), s(UINT64_MAX)}, 2, "tnei r8, -1"},
  };
  for (uint32_t i = 0; i < std::size(cases); ++i) {
    const auto &v = cases[i];
    INFO(v.text);
    auto d = decode_ee_word(v.word, 0xfffffffc);
    REQUIRE(d);
    CHECK(uint32_t(d->opcode) == 0x01000169 + i);
    CHECK(d->opcode == v.opcode);
    CHECK(d->operand_count == v.count);
    for (uint32_t j = 0; j < v.count; ++j)
      CHECK(d->operands[j] == v.operands[j]);
    CHECK(format_ee_instruction(*d) == v.text);
    CHECK(ee_has_delay_slot(v.opcode) == (i >= 5 && i < 14));
    CHECK(ee_annuls_delay_slot(v.opcode) == (i >= 6 && i < 14));
  }
  for (uint32_t word : {0x01095060u, 0x01095062u, 0x0109506cu, 0x0109506eu,
                        0x5901ffffu, 0x5d01ffffu, 0x41040000u}) {
    auto bad = decode_ee_word(word, 0);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().kind == DecodeErrorKind::reserved_encoding);
  }
  for (uint32_t fn : {0x30u, 0x31u, 0x32u, 0x33u, 0x36u})
    for (uint32_t code : {0u, 1u, 1023u}) {
      auto d = decode_ee_word(0x03fe0000 | code << 6 | fn, 0);
      REQUIRE(d);
      CHECK(d->operands[0] == g(31));
      CHECK(d->operands[1] == g(30));
      CHECK(d->operands[2] == u(code, 10));
    }
}

TEST_CASE("R5900 immediate B64 shifts ignore the unused rs field") {
  for (auto op : {0x38u, 0x3au, 0x3bu, 0x3cu, 0x3eu, 0x3fu}) {
    const auto canonical = reemotion::ps2::decode_ee_word(
        (4u << 16) | (2u << 11) | (7u << 6) | op, 0x1000);
    const auto ignored = reemotion::ps2::decode_ee_word(
        (7u << 21) | (4u << 16) | (2u << 11) | (7u << 6) | op, 0x1000);
    REQUIRE(canonical);
    REQUIRE(ignored);
    CHECK(canonical->opcode == ignored->opcode);
    CHECK(canonical->operands == ignored->operands);
  }
  const auto pool = reemotion::ps2::decode_ee_word(0x00ff00ff, 0x1044d0);
  REQUIRE(pool);
  CHECK(pool->opcode == reemotion::ps2::EeOpcode::DSRA32);
}
