#pragma once

#include "reemotion/support/result.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace reemotion::ps2 {

// Explicit IDs from doc/ps2-ir.md. Future additions must not renumber these.
enum class EeOpcode : std::uint32_t {
  ADD = 0x01000169,
  SUB = 0x0100016a,
  DADD = 0x0100016b,
  DADDI = 0x0100016c,
  DSUB = 0x0100016d,
  BLTZAL = 0x0100016e,
  BLTZL = 0x0100016f,
  BGEZL = 0x01000170,
  BLTZALL = 0x01000171,
  BGEZALL = 0x01000172,
  BLEZL = 0x01000173,
  BGTZL = 0x01000174,
  BC0FL = 0x01000175,
  BC0TL = 0x01000176,
  TGE = 0x01000177,
  TGEU = 0x01000178,
  TLT = 0x01000179,
  TLTU = 0x0100017a,
  TNE = 0x0100017b,
  TGEI = 0x0100017c,
  TGEIU = 0x0100017d,
  TLTI = 0x0100017e,
  TLTIU = 0x0100017f,
  TEQI = 0x01000180,
  TNEI = 0x01000181,

#define EE_MMI(name, id, encoding, mask, select, schema, effects, cost)        \
  name = id,
#include "reemotion/ps2/ee_mmi.def"
#undef EE_MMI
  BC0F = 0x01000007,
  BC0T = 0x01000008,
  TEQ = 0x0100006b,
  ABS_S = 0x01000001,
  ADD_S = 0x01000002,
  BC1F = 0x01000009,
  BC1T = 0x0100000a,
  C_EQ_S = 0x01000012,
  C_LE_S = 0x01000013,
  C_LT_S = 0x01000014,
  CVT_S_W = 0x01000016,
  CVT_W_S = 0x01000017,
  DIV_S = 0x0100001c,
  MOV_S = 0x01000040,
  MUL_S = 0x01000046,
  NEG_S = 0x01000049,
  SQRT_S = 0x0100005d,
  SUB_S = 0x01000062,
  BC1FL = 0x0100008d,
  BC1TL = 0x0100008e,
  C_F_S = 0x0100008f,
  RSQRT_S = 0x01000090,
  SUBA_S = 0x01000091,
  MULA_S = 0x01000092,
  MADD_S = 0x01000093,
  MSUB_S = 0x01000094,
  MADDA_S = 0x01000095,
  MSUBA_S = 0x01000096,
  MAX_S = 0x01000097,
  MIN_S = 0x01000098,
  VCALLMS = 0x01000099,
  VCALLMSR = 0x0100009a,
  LQC2 = 0x0100009b,
  VADD = 0x0100009c,
  VMUL = 0x0100009d,
  VMAX = 0x0100009e,
  VMINI = 0x0100009f,
  VISUB = 0x010000a0,
  VIAND = 0x010000a1,
  VIOR = 0x010000a2,
  VMADD = 0x010000a3,
  VMSUB = 0x010000a4,
  VADDA = 0x010000a5,
  VSUBA = 0x010000a6,
  VMULA = 0x010000a7,
  VMADDA = 0x010000a8,
  VMSUBA = 0x010000a9,
  VADDX = 0x010000aa,
  VADDY = 0x010000ab,
  VADDZ = 0x010000ac,
  VADDW = 0x010000ad,
  VSUBX = 0x010000ae,
  VSUBY = 0x010000af,
  VSUBZ = 0x010000b0,
  VSUBW = 0x010000b1,
  VMADDX = 0x010000b2,
  VMADDY = 0x010000b3,
  VMADDZ = 0x010000b4,
  VMADDW = 0x010000b5,
  VMSUBX = 0x010000b6,
  VMSUBY = 0x010000b7,
  VMSUBZ = 0x010000b8,
  VMSUBW = 0x010000b9,
  VMAXX = 0x010000ba,
  VMAXY = 0x010000bb,
  VMAXZ = 0x010000bc,
  VMAXW = 0x010000bd,
  VMINIX = 0x010000be,
  VMINIY = 0x010000bf,
  VMINIZ = 0x010000c0,
  VMINIW = 0x010000c1,
  VMULX = 0x010000c2,
  VMULY = 0x010000c3,
  VMULZ = 0x010000c4,
  VMULW = 0x010000c5,
  VADDAX = 0x010000c6,
  VADDAY = 0x010000c7,
  VADDAZ = 0x010000c8,
  VADDAW = 0x010000c9,
  VSUBAX = 0x010000ca,
  VSUBAY = 0x010000cb,
  VSUBAZ = 0x010000cc,
  VSUBAW = 0x010000cd,
  VMADDAX = 0x010000ce,
  VMADDAY = 0x010000cf,
  VMADDAZ = 0x010000d0,
  VMADDAW = 0x010000d1,
  VMSUBAX = 0x010000d2,
  VMSUBAY = 0x010000d3,
  VMSUBAZ = 0x010000d4,
  VMSUBAW = 0x010000d5,
  VMULAX = 0x010000d6,
  VMULAY = 0x010000d7,
  VMULAZ = 0x010000d8,
  VMULAW = 0x010000d9,
  VDIV = 0x0100006c,
  VMULQ = 0x0100006d,
  VWAITQ = 0x0100006e,
  VMAXI = 0x10000db,
  VMULI = 0x10000dc,
  VMINII = 0x10000dd,
  VADDQ = 0x10000de,
  VMADDQ = 0x10000df,
  VADDI = 0x10000e0,
  VMADDI = 0x10000e1,
  VSUBQ = 0x10000e2,
  VMSUBQ = 0x10000e3,
  VSUBI = 0x10000e4,
  VMSUBI = 0x10000e5,
  VMULAQ = 0x10000e6,
  VMULAI = 0x10000e7,
  VADDAQ = 0x10000e8,
  VMADDAQ = 0x10000e9,
  VADDAI = 0x10000ea,
  VMADDAI = 0x10000eb,
  VSUBAQ = 0x10000ec,
  VMSUBAQ = 0x10000ed,
  VSUBAI = 0x10000ee,
  VMSUBAI = 0x10000ef,
  VSQRT = 0x010000f0,
  VRSQRT = 0x010000f1,
  VABS = 0x010000f2,
  VFTOI0 = 0x010000f3,
  VFTOI4 = 0x010000f4,
  VFTOI12 = 0x010000f5,
  VFTOI15 = 0x010000f6,
  VITOF0 = 0x010000f7,
  VITOF4 = 0x010000f8,
  VITOF12 = 0x010000f9,
  VITOF15 = 0x010000fa,
  VMOVE = 0x010000fb,
  VMR32 = 0x010000fc,
  VOPMULA = 0x010000fd,
  VOPMSUB = 0x010000fe,
  VNOP = 0x010000ff,
  VIADDI = 0x01000100,
  VMFIR = 0x01000101,
  VMTIR = 0x01000102,
  VLQI = 0x01000103,
  VLQD = 0x01000104,
  VSQD = 0x01000105,
  VILWR = 0x01000106,
  VRGET = 0x01000107,
  VRNEXT = 0x01000108,
  VRINIT = 0x01000109,
  VRXOR = 0x0100010a,
  VCLIP = 0x0100010b,
  SQC2 = 0x0100005c,
  LDL = 0x01000030,
  LDR = 0x01000031,
  LWL = 0x01000038,
  LWR = 0x01000039,
  SDL = 0x01000052,
  SDR = 0x01000053,
  SWL = 0x01000066,
  SWR = 0x01000067,
  LWU = 0x0100003a,
  MFC1 = 0x0100003d,
  MTC1 = 0x01000044,
  CFC1 = 0x0100008a,
  CTC1 = 0x0100008b,
  ADDA_S = 0x0100008c,
  VIADD = 0x01000089,
  QMTC2 = 0x0100004f,
  CFC2 = 0x01000083,
  CTC2 = 0x01000084,
  QMFC2 = 0x01000085,
  VSUB = 0x01000086,
  VSQI = 0x01000087,
  VISWR = 0x01000088,
  DI = 0x0100001a,
  EI = 0x01000028,
  ERET = 0x01000082,
  MTHI = 0x0100007e,
  LWC1 = 0x01000037,
  SWC1 = 0x01000065,
  ADDU = 0x01000004,
  AND = 0x01000005,
  BGEZ = 0x0100000c,
  BGEZAL = 0x0100000d,
  BGTZ = 0x0100000e,
  BLEZ = 0x0100000f,
  DADDIU = 0x01000018,
  DADDU = 0x01000019,
  DIV = 0x0100001b,
  DIVU = 0x0100001d,
  DSLL = 0x0100001e,
  DSLL32 = 0x0100001f,
  DSLLV = 0x01000020,
  DSRA = 0x01000021,
  DSRA32 = 0x01000022,
  DSRAV = 0x01000023,
  DSRL = 0x01000024,
  DSRL32 = 0x01000025,
  DSRLV = 0x01000026,
  DSUBU = 0x01000027,
  J = 0x01000029,
  LBU = 0x0100002e,
  LD = 0x0100002f,
  LH = 0x01000032,
  LHU = 0x01000033,
  LQ = 0x01000034,
  MFHI = 0x0100003e,
  MFLO = 0x0100003f,
  MOVN = 0x01000041,
  MOVZ = 0x01000042,
  MTLO = 0x01000045,
  MULT = 0x01000047,
  MULTU = 0x01000048,
  NOR = 0x0100004a,
  SD = 0x01000051,
  SH = 0x01000054,
  SLLV = 0x01000056,
  SLT = 0x01000057,
  SLTIU = 0x01000059,
  SLTU = 0x0100005a,
  SQ = 0x0100005b,
  SRA = 0x0100005e,
  SRAV = 0x0100005f,
  SRL = 0x01000060,
  SRLV = 0x01000061,
  SUBU = 0x01000063,
  XOR = 0x0100006f,
  XORI = 0x01000070,
  ADDI = 0x01000072,
  BEQL = 0x01000073,
  BNEL = 0x01000074,
  BREAK = 0x01000075,
  BLTZ = 0x01000010,
  CACHE = 0x01000015,
  JALR = 0x0100002b,
  MFC0 = 0x0100003c,
  MTC0 = 0x01000043,
  SLTI = 0x01000058,
  SW = 0x01000064,
  SYNC_L = 0x01000068,
  SYNC_P = 0x01000069,
  TLBWI = 0x01000071,
  ADDIU = 0x01000003,
  ANDI = 0x01000006,
  BEQ = 0x0100000b,
  BNE = 0x01000011,
  JAL = 0x0100002a,
  JR = 0x0100002c,
  LB = 0x0100002d,
  LUI = 0x01000035,
  LW = 0x01000036,
  OR = 0x0100004b,
  ORI = 0x0100004c,
  SB = 0x01000050,
  SLL = 0x01000055,
  SYSCALL = 0x0100006a,
};

// Architectural effects only; capability is checked by each execution
// component.
enum class EeMmiSchema : std::uint8_t {
  rrr,
  unary,
  read,
  write,
  div,
  shift,
  scalar,
  sread,
  swrite,
  simm
};
struct EeMmiInfo {
  EeOpcode opcode;
  std::uint32_t encoding, mask, selection_mask;
  EeMmiSchema schema;
  std::uint8_t effects;
  std::uint16_t cost_fp8;
};
inline constexpr EeMmiInfo ee_mmi_registry[] = {
#define EE_MMI(name, id, encoding, mask, select, schema, effects, cost)        \
  {EeOpcode::name, encoding, mask, select, EeMmiSchema::schema, effects, cost},
#include "reemotion/ps2/ee_mmi.def"
#undef EE_MMI
};
// Dense stable-ID index keeps ordinary scalar decode/execution checks O(1).
inline constexpr std::uint32_t ee_opcode_domain_base = 0x01000000;
inline constexpr std::uint32_t ee_mmi_index_extent = [] {
  std::uint32_t extent = 0;
  for (const auto &info : ee_mmi_registry)
    if (const auto next =
            static_cast<std::uint32_t>(info.opcode) - ee_opcode_domain_base + 1;
        next > extent)
      extent = next;
  return extent;
}();
inline constexpr auto ee_mmi_indices = [] {
  std::array<std::int16_t, ee_mmi_index_extent> indices{};
  indices.fill(-1);
  for (std::uint32_t i = 0; i < std::size(ee_mmi_registry); ++i)
    indices[static_cast<std::uint32_t>(ee_mmi_registry[i].opcode) -
            ee_opcode_domain_base] = static_cast<std::int16_t>(i);
  return indices;
}();
[[nodiscard]] constexpr const EeMmiInfo *ee_mmi_info(EeOpcode opcode) noexcept {
  const auto index = static_cast<std::uint32_t>(opcode) - ee_opcode_domain_base;
  if (index >= ee_mmi_indices.size() || ee_mmi_indices[index] < 0)
    return nullptr;
  return &ee_mmi_registry[ee_mmi_indices[index]];
}

enum class OperandKind : std::uint8_t {
  reg = 1,
  signed_immediate = 2,
  unsigned_immediate = 3,
  guest_target = 4,
  component = 5,
  lane_mask = 6,
};
enum class RegisterBank : std::uint8_t {
  none = 0,
  ee_gpr = 1,
  ee_cop0 = 3,
  ee_fpr = 4,
  ee_fcr = 7,
  vu0_vf = 0x10,
  vu0_vi = 0x12,
  vu0_ccr = 0x16
};

struct Operand {
  OperandKind kind{};
  RegisterBank bank{};
  std::uint8_t index{}, width{};
  // Register operands have value=0. Signed immediates use B64 two's complement.
  std::uint64_t value{};
  std::uint8_t lane_mask{};
  bool operator==(const Operand &) const = default;
};

// In-memory decode result, not an IR wire record or an execution
// implementation.
struct DecodedInstruction {
  std::uint32_t pc{}, word{};
  EeOpcode opcode{};
  std::array<Operand, 4> operands{};
  std::uint8_t operand_count{};
};

enum class DecodeErrorKind {
  truncated_input,
  unaligned_pc,
  reserved_encoding,
  unsupported_encoding,
};
struct DecodeError {
  DecodeErrorKind kind;
  std::uint32_t pc, word;
  const char *message;
};

[[nodiscard]] std::string_view decode_error_name(DecodeErrorKind kind) noexcept;
[[nodiscard]] std::string_view ee_mnemonic(EeOpcode opcode) noexcept;
// Shared semantic families keep discovery, costs and execution in agreement.
[[nodiscard]] bool ee_is_link_branch(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_is_trap(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_is_checked_arithmetic(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_has_delay_slot(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_annuls_delay_slot(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_is_cop1(EeOpcode opcode) noexcept;
// Classifies decoded macro families; this is not a runtime capability check.
[[nodiscard]] bool ee_is_vu_vector_macro(EeOpcode opcode) noexcept;
// Implicit VU ACC destination; its encoded fd bits belong to the opcode.
[[nodiscard]] bool ee_is_vu_acc_macro(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_is_vu_integer_macro(EeOpcode opcode) noexcept;
// Q-producing/waiting macros use component operands, not a vector write mask.
[[nodiscard]] bool ee_is_vu_q_macro(EeOpcode opcode) noexcept;
// Unary/transfer type3 writes ft; no second VF input exists.
[[nodiscard]] bool ee_is_vu_unary_macro(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_is_vu_macro(EeOpcode opcode) noexcept;
[[nodiscard]] bool ee_is_vu_misc_macro(EeOpcode opcode) noexcept;
// Broadcast/scalar families normalize to their ordinary opcode; others pass
// through. Component is x/y/z/w=0..3, vector4, I5 or published Q6.
[[nodiscard]] EeOpcode ee_vu_macro_base(EeOpcode opcode) noexcept;
[[nodiscard]] std::uint8_t ee_vu_macro_component(EeOpcode opcode) noexcept;
[[nodiscard]] Result<DecodedInstruction, DecodeError>
decode_ee_word(std::uint32_t word, std::uint32_t pc) noexcept;
// Reads only the first four bytes; byte order is independent of the host.
[[nodiscard]] Result<DecodedInstruction, DecodeError>
decode_ee_bytes(std::span<const std::byte> bytes, std::uint32_t pc) noexcept;
// Accepts a successful decode result; prints canonical mnemonics without
// aliases.
[[nodiscard]] std::string
format_ee_instruction(const DecodedInstruction &instruction);

} // namespace reemotion::ps2
