#include "reemotion/ps2/ee_decode.hpp"

#include <cstdio>

namespace reemotion::ps2 {
namespace {
Operand reg(std::uint8_t index, std::uint8_t width) noexcept {
  return {OperandKind::reg, RegisterBank::ee_gpr, index, width, 0};
}
std::int32_t signed16(std::uint32_t bits) noexcept {
  // Every conversion and subtraction is representable, including 0x8000.
  return static_cast<std::int32_t>((bits & 0xffffU) ^ 0x8000U) - 0x8000;
}
Operand signed_imm(std::uint32_t bits) noexcept {
  // Store a sign-extended bit pattern in the unsigned payload. The operand's
  // kind and width carry signedness; host casts must not define EE semantics.
  return {
      OperandKind::signed_immediate, RegisterBank::none, 0, 16,
      static_cast<std::uint64_t>(static_cast<std::int64_t>(signed16(bits)))};
}
Operand unsigned_imm(std::uint32_t bits, std::uint8_t width = 16) noexcept {
  return {OperandKind::unsigned_immediate, RegisterBank::none, 0, width, bits};
}
Operand target(std::uint32_t address) noexcept {
  return {OperandKind::guest_target, RegisterBank::none, 0, 32, address};
}
std::string hex32(std::uint32_t value) {
  char buffer[11];
  std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(value));
  return buffer;
}
std::string print_operand(const Operand &operand) {
  switch (operand.kind) {
  case OperandKind::reg:
    return std::string(operand.bank == RegisterBank::ee_cop0   ? "c0r"
                       : operand.bank == RegisterBank::ee_fpr  ? "f"
                       : operand.bank == RegisterBank::ee_fcr  ? "fcr"
                       : operand.bank == RegisterBank::vu0_vf  ? "vf"
                       : operand.bank == RegisterBank::vu0_vi  ? "vi"
                       : operand.bank == RegisterBank::vu0_ccr ? "c2r"
                                                               : "r") +
           std::to_string(operand.index);
  case OperandKind::signed_immediate:
    return std::to_string(
        signed16(static_cast<std::uint32_t>(operand.value & 0xffffU)));
  case OperandKind::unsigned_immediate:
    return operand.width == 5
               ? std::to_string(operand.value)
               : hex32(static_cast<std::uint32_t>(operand.value));
  case OperandKind::component:
  case OperandKind::lane_mask:
    return std::to_string(operand.value);
  case OperandKind::guest_target:
    return hex32(static_cast<std::uint32_t>(operand.value));
  }
  return "?";
}
} // namespace

std::string_view decode_error_name(DecodeErrorKind kind) noexcept {
  switch (kind) {
  case DecodeErrorKind::truncated_input:
    return "truncated_input";
  case DecodeErrorKind::unaligned_pc:
    return "unaligned_pc";
  case DecodeErrorKind::reserved_encoding:
    return "reserved_encoding";
  case DecodeErrorKind::unsupported_encoding:
    return "unsupported_encoding";
  }
  return "unknown";
}
std::string_view ee_mnemonic(EeOpcode opcode) noexcept {
  switch (opcode) {
  case EeOpcode::MADD:
    return "madd";
  case EeOpcode::MADDU:
    return "maddu";
  case EeOpcode::PLZCW:
    return "plzcw";
  case EeOpcode::MFHI1:
    return "mfhi1";
  case EeOpcode::MTHI1:
    return "mthi1";
  case EeOpcode::MFLO1:
    return "mflo1";
  case EeOpcode::MTLO1:
    return "mtlo1";
  case EeOpcode::MULT1:
    return "mult1";
  case EeOpcode::MULTU1:
    return "multu1";
  case EeOpcode::DIV1:
    return "div1";
  case EeOpcode::DIVU1:
    return "divu1";
  case EeOpcode::MADD1:
    return "madd1";
  case EeOpcode::MADDU1:
    return "maddu1";
  case EeOpcode::PMFHL_LW:
    return "pmfhl.lw";
  case EeOpcode::PMFHL_UW:
    return "pmfhl.uw";
  case EeOpcode::PMFHL_SLW:
    return "pmfhl.slw";
  case EeOpcode::PMFHL_LH:
    return "pmfhl.lh";
  case EeOpcode::PMFHL_SH:
    return "pmfhl.sh";
  case EeOpcode::PMTHL_LW:
    return "pmthl.lw";
  case EeOpcode::PSLLH:
    return "psllh";
  case EeOpcode::PSRLH:
    return "psrlh";
  case EeOpcode::PSRAH:
    return "psrah";
  case EeOpcode::PSLLW:
    return "psllw";
  case EeOpcode::PSRLW:
    return "psrlw";
  case EeOpcode::PSRAW:
    return "psraw";
  case EeOpcode::PADDW:
    return "paddw";
  case EeOpcode::PSUBW:
    return "psubw";
  case EeOpcode::PCGTW:
    return "pcgtw";
  case EeOpcode::PMAXW:
    return "pmaxw";
  case EeOpcode::PADDH:
    return "paddh";
  case EeOpcode::PSUBH:
    return "psubh";
  case EeOpcode::PCGTH:
    return "pcgth";
  case EeOpcode::PMAXH:
    return "pmaxh";
  case EeOpcode::PADDB:
    return "paddb";
  case EeOpcode::PSUBB:
    return "psubb";
  case EeOpcode::PCGTB:
    return "pcgtb";
  case EeOpcode::PADDSW:
    return "paddsw";
  case EeOpcode::PSUBSW:
    return "psubsw";
  case EeOpcode::PEXTLW:
    return "pextlw";
  case EeOpcode::PPACW:
    return "ppacw";
  case EeOpcode::PADDSH:
    return "paddsh";
  case EeOpcode::PSUBSH:
    return "psubsh";
  case EeOpcode::PEXTLH:
    return "pextlh";
  case EeOpcode::PPACH:
    return "ppach";
  case EeOpcode::PADDSB:
    return "paddsb";
  case EeOpcode::PSUBSB:
    return "psubsb";
  case EeOpcode::PEXTLB:
    return "pextlb";
  case EeOpcode::PPACB:
    return "ppacb";
  case EeOpcode::PEXT5:
    return "pext5";
  case EeOpcode::PPAC5:
    return "ppac5";
  case EeOpcode::PABSW:
    return "pabsw";
  case EeOpcode::PCEQW:
    return "pceqw";
  case EeOpcode::PMINW:
    return "pminw";
  case EeOpcode::PADSBH:
    return "padsbh";
  case EeOpcode::PABSH:
    return "pabsh";
  case EeOpcode::PCEQH:
    return "pceqh";
  case EeOpcode::PMINH:
    return "pminh";
  case EeOpcode::PCEQB:
    return "pceqb";
  case EeOpcode::PADDUW:
    return "padduw";
  case EeOpcode::PSUBUW:
    return "psubuw";
  case EeOpcode::PEXTUW:
    return "pextuw";
  case EeOpcode::PADDUH:
    return "padduh";
  case EeOpcode::PSUBUH:
    return "psubuh";
  case EeOpcode::PEXTUH:
    return "pextuh";
  case EeOpcode::PADDUB:
    return "paddub";
  case EeOpcode::PSUBUB:
    return "psubub";
  case EeOpcode::PEXTUB:
    return "pextub";
  case EeOpcode::QFSRV:
    return "qfsrv";
  case EeOpcode::PMADDW:
    return "pmaddw";
  case EeOpcode::PSLLVW:
    return "psllvw";
  case EeOpcode::PSRLVW:
    return "psrlvw";
  case EeOpcode::PMSUBW:
    return "pmsubw";
  case EeOpcode::PMFHI:
    return "pmfhi";
  case EeOpcode::PMFLO:
    return "pmflo";
  case EeOpcode::PINTH:
    return "pinth";
  case EeOpcode::PMULTW:
    return "pmultw";
  case EeOpcode::PDIVW:
    return "pdivw";
  case EeOpcode::PCPYLD:
    return "pcpyld";
  case EeOpcode::PMADDH:
    return "pmaddh";
  case EeOpcode::PHMADH:
    return "phmadh";
  case EeOpcode::PAND:
    return "pand";
  case EeOpcode::PXOR:
    return "pxor";
  case EeOpcode::PMSUBH:
    return "pmsubh";
  case EeOpcode::PHMSBH:
    return "phmsbh";
  case EeOpcode::PEXEH:
    return "pexeh";
  case EeOpcode::PREVH:
    return "prevh";
  case EeOpcode::PMULTH:
    return "pmulth";
  case EeOpcode::PDIVBW:
    return "pdivbw";
  case EeOpcode::PEXEW:
    return "pexew";
  case EeOpcode::PROT3W:
    return "prot3w";
  case EeOpcode::PMADDUW:
    return "pmadduw";
  case EeOpcode::PSRAVW:
    return "psravw";
  case EeOpcode::PMTHI:
    return "pmthi";
  case EeOpcode::PMTLO:
    return "pmtlo";
  case EeOpcode::PINTEH:
    return "pinteh";
  case EeOpcode::PMULTUW:
    return "pmultuw";
  case EeOpcode::PDIVUW:
    return "pdivuw";
  case EeOpcode::PCPYUD:
    return "pcpyud";
  case EeOpcode::POR:
    return "por";
  case EeOpcode::PNOR:
    return "pnor";
  case EeOpcode::PEXCH:
    return "pexch";
  case EeOpcode::PCPYH:
    return "pcpyh";
  case EeOpcode::PEXCW:
    return "pexcw";
  case EeOpcode::MFSA:
    return "mfsa";
  case EeOpcode::MTSA:
    return "mtsa";
  case EeOpcode::MTSAB:
    return "mtsab";
  case EeOpcode::MTSAH:
    return "mtsah";
  case EeOpcode::VABS:
    return "vabs";
  case EeOpcode::VFTOI0:
    return "vftoi0";
  case EeOpcode::VFTOI4:
    return "vftoi4";
  case EeOpcode::VFTOI12:
    return "vftoi12";
  case EeOpcode::VFTOI15:
    return "vftoi15";
  case EeOpcode::VITOF0:
    return "vitof0";
  case EeOpcode::VITOF4:
    return "vitof4";
  case EeOpcode::VITOF12:
    return "vitof12";
  case EeOpcode::VITOF15:
    return "vitof15";
  case EeOpcode::VMOVE:
    return "vmove";
  case EeOpcode::VMR32:
    return "vmr32";
  case EeOpcode::VOPMULA:
    return "vopmula";
  case EeOpcode::VOPMSUB:
    return "vopmsub";
  case EeOpcode::VNOP:
    return "vnop";
  case EeOpcode::VIADDI:
    return "viaddi";
  case EeOpcode::VMFIR:
    return "vmfir";
  case EeOpcode::VMTIR:
    return "vmtir";
  case EeOpcode::VLQI:
    return "vlqi";
  case EeOpcode::VLQD:
    return "vlqd";
  case EeOpcode::VSQD:
    return "vsqd";
  case EeOpcode::VILWR:
    return "vilwr";
  case EeOpcode::VRGET:
    return "vrget";
  case EeOpcode::VRNEXT:
    return "vrnext";
  case EeOpcode::VRINIT:
    return "vrinit";
  case EeOpcode::VRXOR:
    return "vrxor";
  case EeOpcode::VCLIP:
    return "vclipw";
  case EeOpcode::VDIV:
    return "vdiv";
  case EeOpcode::VSQRT:
    return "vsqrt";
  case EeOpcode::VRSQRT:
    return "vrsqrt";
  case EeOpcode::VWAITQ:
    return "vwaitq";
  case EeOpcode::VMULQ:
    return "vmulq";
  case EeOpcode::VMAXI:
    return "vmaxi";
  case EeOpcode::VMULI:
    return "vmuli";
  case EeOpcode::VMINII:
    return "vminii";
  case EeOpcode::VADDQ:
    return "vaddq";
  case EeOpcode::VMADDQ:
    return "vmaddq";
  case EeOpcode::VADDI:
    return "vaddi";
  case EeOpcode::VMADDI:
    return "vmaddi";
  case EeOpcode::VSUBQ:
    return "vsubq";
  case EeOpcode::VMSUBQ:
    return "vmsubq";
  case EeOpcode::VSUBI:
    return "vsubi";
  case EeOpcode::VMSUBI:
    return "vmsubi";
  case EeOpcode::VMULAQ:
    return "vmulaq";
  case EeOpcode::VMULAI:
    return "vmulai";
  case EeOpcode::VADDAQ:
    return "vaddaq";
  case EeOpcode::VMADDAQ:
    return "vmaddaq";
  case EeOpcode::VADDAI:
    return "vaddai";
  case EeOpcode::VMADDAI:
    return "vmaddai";
  case EeOpcode::VSUBAQ:
    return "vsubaq";
  case EeOpcode::VMSUBAQ:
    return "vmsubaq";
  case EeOpcode::VSUBAI:
    return "vsubai";
  case EeOpcode::VMSUBAI:
    return "vmsubai";
  case EeOpcode::ABS_S:
    return "abs.s";
  case EeOpcode::ADD_S:
    return "add.s";
  case EeOpcode::SUB_S:
    return "sub.s";
  case EeOpcode::MUL_S:
    return "mul.s";
  case EeOpcode::DIV_S:
    return "div.s";
  case EeOpcode::SQRT_S:
    return "sqrt.s";
  case EeOpcode::MOV_S:
    return "mov.s";
  case EeOpcode::NEG_S:
    return "neg.s";
  case EeOpcode::BC1F:
    return "bc1f";
  case EeOpcode::BC1T:
    return "bc1t";
  case EeOpcode::BC1FL:
    return "bc1fl";
  case EeOpcode::BC1TL:
    return "bc1tl";
  case EeOpcode::C_EQ_S:
    return "c.eq.s";
  case EeOpcode::C_LT_S:
    return "c.lt.s";
  case EeOpcode::C_LE_S:
    return "c.le.s";
  case EeOpcode::C_F_S:
    return "c.f.s";
  case EeOpcode::CVT_S_W:
    return "cvt.s.w";
  case EeOpcode::CVT_W_S:
    return "cvt.w.s";
  case EeOpcode::RSQRT_S:
    return "rsqrt.s";
  case EeOpcode::SUBA_S:
    return "suba.s";
  case EeOpcode::MULA_S:
    return "mula.s";
  case EeOpcode::MADD_S:
    return "madd.s";
  case EeOpcode::MSUB_S:
    return "msub.s";
  case EeOpcode::MADDA_S:
    return "madda.s";
  case EeOpcode::MSUBA_S:
    return "msuba.s";
  case EeOpcode::MAX_S:
    return "max.s";
  case EeOpcode::MIN_S:
    return "min.s";
  case EeOpcode::LDL:
    return "ldl";
  case EeOpcode::LDR:
    return "ldr";
  case EeOpcode::LWL:
    return "lwl";
  case EeOpcode::LWR:
    return "lwr";
  case EeOpcode::SDL:
    return "sdl";
  case EeOpcode::SDR:
    return "sdr";
  case EeOpcode::SWL:
    return "swl";
  case EeOpcode::SWR:
    return "swr";
  case EeOpcode::LWU:
    return "lwu";
  case EeOpcode::MFC1:
    return "mfc1";
  case EeOpcode::MTC1:
    return "mtc1";
  case EeOpcode::CFC1:
    return "cfc1";
  case EeOpcode::CTC1:
    return "ctc1";
  case EeOpcode::ADDA_S:
    return "adda.s";
  case EeOpcode::VIADD:
    return "viadd";
  case EeOpcode::VISUB:
    return "visub";
  case EeOpcode::VIAND:
    return "viand";
  case EeOpcode::VIOR:
    return "vior";
  case EeOpcode::VADD:
    return "vadd";
  case EeOpcode::VMUL:
    return "vmul";
  case EeOpcode::VMAX:
    return "vmax";
  case EeOpcode::VMINI:
    return "vmini";
  case EeOpcode::VMADD:
    return "vmadd";
  case EeOpcode::VMSUB:
    return "vmsub";
  case EeOpcode::VADDA:
    return "vadda";
  case EeOpcode::VSUBA:
    return "vsuba";
  case EeOpcode::VMULA:
    return "vmula";
  case EeOpcode::VMADDA:
    return "vmadda";
  case EeOpcode::VMSUBA:
    return "vmsuba";
  case EeOpcode::VADDX:
    return "vaddx";
  case EeOpcode::VADDY:
    return "vaddy";
  case EeOpcode::VADDZ:
    return "vaddz";
  case EeOpcode::VADDW:
    return "vaddw";
  case EeOpcode::VSUBX:
    return "vsubx";
  case EeOpcode::VSUBY:
    return "vsuby";
  case EeOpcode::VSUBZ:
    return "vsubz";
  case EeOpcode::VSUBW:
    return "vsubw";
  case EeOpcode::VMADDX:
    return "vmaddx";
  case EeOpcode::VMADDY:
    return "vmaddy";
  case EeOpcode::VMADDZ:
    return "vmaddz";
  case EeOpcode::VMADDW:
    return "vmaddw";
  case EeOpcode::VMSUBX:
    return "vmsubx";
  case EeOpcode::VMSUBY:
    return "vmsuby";
  case EeOpcode::VMSUBZ:
    return "vmsubz";
  case EeOpcode::VMSUBW:
    return "vmsubw";
  case EeOpcode::VMAXX:
    return "vmaxx";
  case EeOpcode::VMAXY:
    return "vmaxy";
  case EeOpcode::VMAXZ:
    return "vmaxz";
  case EeOpcode::VMAXW:
    return "vmaxw";
  case EeOpcode::VMINIX:
    return "vminix";
  case EeOpcode::VMINIY:
    return "vminiy";
  case EeOpcode::VMINIZ:
    return "vminiz";
  case EeOpcode::VMINIW:
    return "vminiw";
  case EeOpcode::VMULX:
    return "vmulx";
  case EeOpcode::VMULY:
    return "vmuly";
  case EeOpcode::VMULZ:
    return "vmulz";
  case EeOpcode::VMULW:
    return "vmulw";
  case EeOpcode::VADDAX:
    return "vaddax";
  case EeOpcode::VADDAY:
    return "vadday";
  case EeOpcode::VADDAZ:
    return "vaddaz";
  case EeOpcode::VADDAW:
    return "vaddaw";
  case EeOpcode::VSUBAX:
    return "vsubax";
  case EeOpcode::VSUBAY:
    return "vsubay";
  case EeOpcode::VSUBAZ:
    return "vsubaz";
  case EeOpcode::VSUBAW:
    return "vsubaw";
  case EeOpcode::VMADDAX:
    return "vmaddax";
  case EeOpcode::VMADDAY:
    return "vmadday";
  case EeOpcode::VMADDAZ:
    return "vmaddaz";
  case EeOpcode::VMADDAW:
    return "vmaddaw";
  case EeOpcode::VMSUBAX:
    return "vmsubax";
  case EeOpcode::VMSUBAY:
    return "vmsubay";
  case EeOpcode::VMSUBAZ:
    return "vmsubaz";
  case EeOpcode::VMSUBAW:
    return "vmsubaw";
  case EeOpcode::VMULAX:
    return "vmulax";
  case EeOpcode::VMULAY:
    return "vmulay";
  case EeOpcode::VMULAZ:
    return "vmulaz";
  case EeOpcode::VMULAW:
    return "vmulaw";
  case EeOpcode::CFC2:
    return "cfc2";
  case EeOpcode::CTC2:
    return "ctc2";
  case EeOpcode::VCALLMS:
    return "vcallms";
  case EeOpcode::VCALLMSR:
    return "vcallmsr";
  case EeOpcode::QMFC2:
    return "qmfc2";
  case EeOpcode::LQC2:
    return "lqc2";
  case EeOpcode::SQC2:
    return "sqc2";
  case EeOpcode::QMTC2:
    return "qmtc2";
  case EeOpcode::VSUB:
    return "vsub";
  case EeOpcode::VSQI:
    return "vsqi";
  case EeOpcode::VISWR:
    return "viswr";
  case EeOpcode::DI:
    return "di";
  case EeOpcode::EI:
    return "ei";
  case EeOpcode::ERET:
    return "eret";
  case EeOpcode::MTHI:
    return "mthi";
  case EeOpcode::LWC1:
    return "lwc1";
  case EeOpcode::SWC1:
    return "swc1";
  case EeOpcode::ADDU:
    return "addu";
  case EeOpcode::AND:
    return "and";
  case EeOpcode::BGEZ:
    return "bgez";
  case EeOpcode::ADD:
    return "add";
  case EeOpcode::SUB:
    return "sub";
  case EeOpcode::DADD:
    return "dadd";
  case EeOpcode::DADDI:
    return "daddi";
  case EeOpcode::DSUB:
    return "dsub";
  case EeOpcode::BLTZAL:
    return "bltzal";
  case EeOpcode::BLTZL:
    return "bltzl";
  case EeOpcode::BGEZL:
    return "bgezl";
  case EeOpcode::BLTZALL:
    return "bltzall";
  case EeOpcode::BGEZALL:
    return "bgezall";
  case EeOpcode::BLEZL:
    return "blezl";
  case EeOpcode::BGTZL:
    return "bgtzl";
  case EeOpcode::BC0FL:
    return "bc0fl";
  case EeOpcode::BC0TL:
    return "bc0tl";
  case EeOpcode::TGE:
    return "tge";
  case EeOpcode::TGEU:
    return "tgeu";
  case EeOpcode::TLT:
    return "tlt";
  case EeOpcode::TLTU:
    return "tltu";
  case EeOpcode::TNE:
    return "tne";
  case EeOpcode::TGEI:
    return "tgei";
  case EeOpcode::TGEIU:
    return "tgeiu";
  case EeOpcode::TLTI:
    return "tlti";
  case EeOpcode::TLTIU:
    return "tltiu";
  case EeOpcode::TEQI:
    return "teqi";
  case EeOpcode::TNEI:
    return "tnei";
  case EeOpcode::BC0F:
    return "bc0f";
  case EeOpcode::BC0T:
    return "bc0t";
  case EeOpcode::TEQ:
    return "teq";
  case EeOpcode::BGEZAL:
    return "bgezal";
  case EeOpcode::BGTZ:
    return "bgtz";
  case EeOpcode::BLEZ:
    return "blez";
  case EeOpcode::DADDIU:
    return "daddiu";
  case EeOpcode::DADDU:
    return "daddu";
  case EeOpcode::DIV:
    return "div";
  case EeOpcode::DIVU:
    return "divu";
  case EeOpcode::DSLL:
    return "dsll";
  case EeOpcode::DSLL32:
    return "dsll32";
  case EeOpcode::DSLLV:
    return "dsllv";
  case EeOpcode::DSRA:
    return "dsra";
  case EeOpcode::DSRA32:
    return "dsra32";
  case EeOpcode::DSRAV:
    return "dsrav";
  case EeOpcode::DSRL:
    return "dsrl";
  case EeOpcode::DSRL32:
    return "dsrl32";
  case EeOpcode::DSRLV:
    return "dsrlv";
  case EeOpcode::DSUBU:
    return "dsubu";
  case EeOpcode::J:
    return "j";
  case EeOpcode::LBU:
    return "lbu";
  case EeOpcode::LD:
    return "ld";
  case EeOpcode::LH:
    return "lh";
  case EeOpcode::LHU:
    return "lhu";
  case EeOpcode::LQ:
    return "lq";
  case EeOpcode::MFHI:
    return "mfhi";
  case EeOpcode::MFLO:
    return "mflo";
  case EeOpcode::MOVN:
    return "movn";
  case EeOpcode::MOVZ:
    return "movz";
  case EeOpcode::MTLO:
    return "mtlo";
  case EeOpcode::MULT:
    return "mult";
  case EeOpcode::MULTU:
    return "multu";
  case EeOpcode::NOR:
    return "nor";
  case EeOpcode::SD:
    return "sd";
  case EeOpcode::SH:
    return "sh";
  case EeOpcode::SLLV:
    return "sllv";
  case EeOpcode::SLT:
    return "slt";
  case EeOpcode::SLTIU:
    return "sltiu";
  case EeOpcode::SLTU:
    return "sltu";
  case EeOpcode::SQ:
    return "sq";
  case EeOpcode::SRA:
    return "sra";
  case EeOpcode::SRAV:
    return "srav";
  case EeOpcode::SRL:
    return "srl";
  case EeOpcode::SRLV:
    return "srlv";
  case EeOpcode::SUBU:
    return "subu";
  case EeOpcode::XOR:
    return "xor";
  case EeOpcode::XORI:
    return "xori";
  case EeOpcode::ADDI:
    return "addi";
  case EeOpcode::BEQL:
    return "beql";
  case EeOpcode::BNEL:
    return "bnel";
  case EeOpcode::BREAK:
    return "break";
  case EeOpcode::BLTZ:
    return "bltz";
  case EeOpcode::CACHE:
    return "cache";
  case EeOpcode::JALR:
    return "jalr";
  case EeOpcode::MFC0:
    return "mfc0";
  case EeOpcode::MTC0:
    return "mtc0";
  case EeOpcode::SLTI:
    return "slti";
  case EeOpcode::SW:
    return "sw";
  case EeOpcode::SYNC_L:
    return "sync.l";
  case EeOpcode::SYNC_P:
    return "sync.p";
  case EeOpcode::TLBWI:
    return "tlbwi";
  case EeOpcode::ADDIU:
    return "addiu";
  case EeOpcode::ANDI:
    return "andi";
  case EeOpcode::BEQ:
    return "beq";
  case EeOpcode::BNE:
    return "bne";
  case EeOpcode::JAL:
    return "jal";
  case EeOpcode::JR:
    return "jr";
  case EeOpcode::LB:
    return "lb";
  case EeOpcode::LUI:
    return "lui";
  case EeOpcode::LW:
    return "lw";
  case EeOpcode::OR:
    return "or";
  case EeOpcode::ORI:
    return "ori";
  case EeOpcode::SB:
    return "sb";
  case EeOpcode::SLL:
    return "sll";
  case EeOpcode::SYSCALL:
    return "syscall";
  }
  return "unknown";
}

bool ee_is_link_branch(EeOpcode op) noexcept {
  return op == EeOpcode::BLTZAL || op == EeOpcode::BGEZAL ||
         op == EeOpcode::BLTZALL || op == EeOpcode::BGEZALL;
}
bool ee_is_trap(EeOpcode op) noexcept {
  return op == EeOpcode::TEQ || (op >= EeOpcode::TGE && op <= EeOpcode::TNEI);
}
bool ee_is_checked_arithmetic(EeOpcode op) noexcept {
  return op == EeOpcode::ADDI || (op >= EeOpcode::ADD && op <= EeOpcode::DSUB);
}
bool ee_has_delay_slot(EeOpcode opcode) noexcept {
  switch (opcode) {
  case EeOpcode::BLTZAL:
  case EeOpcode::BLTZL:
  case EeOpcode::BGEZL:
  case EeOpcode::BLTZALL:
  case EeOpcode::BGEZALL:
  case EeOpcode::BLEZL:
  case EeOpcode::BGTZL:
  case EeOpcode::BC0FL:
  case EeOpcode::BC0TL:

  case EeOpcode::BC0F:
  case EeOpcode::BC0T:
  case EeOpcode::BEQ:
  case EeOpcode::BNE:
  case EeOpcode::BLTZ:
  case EeOpcode::BGEZ:
  case EeOpcode::BGEZAL:
  case EeOpcode::BGTZ:
  case EeOpcode::BLEZ:
  case EeOpcode::BEQL:
  case EeOpcode::BNEL:
  case EeOpcode::BC1F:
  case EeOpcode::BC1T:
  case EeOpcode::BC1FL:
  case EeOpcode::BC1TL:
  case EeOpcode::J:
  case EeOpcode::JAL:
  case EeOpcode::JR:
  case EeOpcode::JALR:
    return true;
  default:
    return false;
  }
}
bool ee_annuls_delay_slot(EeOpcode opcode) noexcept {
  return opcode == EeOpcode::BLTZL || opcode == EeOpcode::BGEZL ||
         opcode == EeOpcode::BLTZALL || opcode == EeOpcode::BGEZALL ||
         opcode == EeOpcode::BLEZL || opcode == EeOpcode::BGTZL ||
         opcode == EeOpcode::BC0FL || opcode == EeOpcode::BC0TL ||
         opcode == EeOpcode::BEQL || opcode == EeOpcode::BNEL ||
         opcode == EeOpcode::BC1FL || opcode == EeOpcode::BC1TL;
}

bool ee_is_vu_vector_macro(EeOpcode opcode) noexcept {
  opcode = ee_vu_macro_base(opcode);
  return opcode == EeOpcode::VSUB || opcode == EeOpcode::VADD ||
         opcode == EeOpcode::VMUL || opcode == EeOpcode::VMAX ||
         opcode == EeOpcode::VMINI || opcode == EeOpcode::VMADD ||
         opcode == EeOpcode::VMSUB || opcode == EeOpcode::VOPMSUB;
}
bool ee_is_vu_acc_macro(EeOpcode opcode) noexcept {
  opcode = ee_vu_macro_base(opcode);
  return opcode == EeOpcode::VADDA || opcode == EeOpcode::VSUBA ||
         opcode == EeOpcode::VMULA || opcode == EeOpcode::VMADDA ||
         opcode == EeOpcode::VMSUBA || opcode == EeOpcode::VOPMULA;
}
bool ee_is_vu_integer_macro(EeOpcode opcode) noexcept {
  return opcode == EeOpcode::VIADD || opcode == EeOpcode::VISUB ||
         opcode == EeOpcode::VIAND || opcode == EeOpcode::VIOR;
}
bool ee_is_vu_q_macro(EeOpcode opcode) noexcept {
  return opcode == EeOpcode::VDIV || opcode == EeOpcode::VSQRT ||
         opcode == EeOpcode::VRSQRT || opcode == EeOpcode::VWAITQ;
}
bool ee_is_vu_unary_macro(EeOpcode opcode) noexcept {
  const auto id = static_cast<std::uint32_t>(opcode);
  return id >= 0x010000f2 && id <= 0x010000fc;
}
bool ee_is_vu_macro(EeOpcode opcode) noexcept {
  return ee_is_vu_vector_macro(opcode) || ee_is_vu_acc_macro(opcode) ||
         ee_is_vu_integer_macro(opcode) || ee_is_vu_q_macro(opcode) ||
         ee_is_vu_unary_macro(opcode) || opcode == EeOpcode::VNOP ||
         opcode == EeOpcode::VSQI || opcode == EeOpcode::VISWR ||
         ee_is_vu_misc_macro(opcode);
}
bool ee_is_vu_misc_macro(EeOpcode opcode) noexcept {
  const auto id = static_cast<std::uint32_t>(opcode);
  return id >= 0x01000100 && id <= 0x0100010b;
}
EeOpcode ee_vu_macro_base(EeOpcode opcode) noexcept {
  if (opcode == EeOpcode::VMULQ)
    return EeOpcode::VMUL;
  const auto id = static_cast<std::uint32_t>(opcode);
  if (id >= 0x010000db && id <= 0x010000ef) {
    constexpr std::array bases{
        EeOpcode::VMAX,   EeOpcode::VMUL,  EeOpcode::VMINI,  EeOpcode::VADD,
        EeOpcode::VMADD,  EeOpcode::VADD,  EeOpcode::VMADD,  EeOpcode::VSUB,
        EeOpcode::VMSUB,  EeOpcode::VSUB,  EeOpcode::VMSUB,  EeOpcode::VMULA,
        EeOpcode::VMULA,  EeOpcode::VADDA, EeOpcode::VMADDA, EeOpcode::VADDA,
        EeOpcode::VMADDA, EeOpcode::VSUBA, EeOpcode::VMSUBA, EeOpcode::VSUBA,
        EeOpcode::VMSUBA,
    };
    return bases[id - 0x010000db];
  }
  if (id < 0x010000aa || id > 0x010000d9)
    return opcode;
  constexpr std::array bases{
      EeOpcode::VADD,  EeOpcode::VSUB,   EeOpcode::VMADD,  EeOpcode::VMSUB,
      EeOpcode::VMAX,  EeOpcode::VMINI,  EeOpcode::VMUL,   EeOpcode::VADDA,
      EeOpcode::VSUBA, EeOpcode::VMADDA, EeOpcode::VMSUBA, EeOpcode::VMULA};
  return bases[(id - 0x010000aa) / 4];
}
std::uint8_t ee_vu_macro_component(EeOpcode opcode) noexcept {
  if (opcode == EeOpcode::VMULQ)
    return 6;
  const auto id = static_cast<std::uint32_t>(opcode);
  if (id >= 0x010000db && id <= 0x010000ef) {
    constexpr std::array<std::uint8_t, 21> components{
        5, 5, 5, 6, 6, 5, 5, 6, 6, 5, 5, 6, 5, 6, 6, 5, 5, 6, 6, 5, 5};
    return components[id - 0x010000db];
  }
  return id >= 0x010000aa && id <= 0x010000d9 ? (id - 0x010000aa) % 4 : 4;
}
bool ee_is_cop1(EeOpcode opcode) noexcept {
  switch (opcode) {
  case EeOpcode::MFC1:
  case EeOpcode::MTC1:
  case EeOpcode::CFC1:
  case EeOpcode::CTC1:
  case EeOpcode::LWC1:
  case EeOpcode::SWC1:
  case EeOpcode::BC1F:
  case EeOpcode::BC1T:
  case EeOpcode::BC1FL:
  case EeOpcode::BC1TL:
  case EeOpcode::ABS_S:
  case EeOpcode::ADD_S:
  case EeOpcode::SUB_S:
  case EeOpcode::MUL_S:
  case EeOpcode::DIV_S:
  case EeOpcode::SQRT_S:
  case EeOpcode::MOV_S:
  case EeOpcode::NEG_S:
  case EeOpcode::C_EQ_S:
  case EeOpcode::C_LT_S:
  case EeOpcode::C_LE_S:
  case EeOpcode::C_F_S:
  case EeOpcode::CVT_S_W:
  case EeOpcode::CVT_W_S:
  case EeOpcode::RSQRT_S:
  case EeOpcode::ADDA_S:
  case EeOpcode::SUBA_S:
  case EeOpcode::MULA_S:
  case EeOpcode::MADD_S:
  case EeOpcode::MSUB_S:
  case EeOpcode::MADDA_S:
  case EeOpcode::MSUBA_S:
  case EeOpcode::MAX_S:
  case EeOpcode::MIN_S:
    return true;
  default:
    return false;
  }
}

Result<DecodedInstruction, DecodeError>
decode_ee_word(std::uint32_t word, std::uint32_t pc) noexcept {
  // Operand widths express guest reads/writeback, not host register sizes.
  // Decoding neither executes a delay slot nor validates a memory address.
  if (pc & 3U)
    return failure(DecodeError{DecodeErrorKind::unaligned_pc, pc, word,
                               "EE instruction PC must be four-byte aligned"});
  DecodedInstruction out{};
  out.pc = pc;
  out.word = word;
  const auto primary = word >> 26;
  const auto rs = static_cast<std::uint8_t>((word >> 21) & 31U);
  const auto rt = static_cast<std::uint8_t>((word >> 16) & 31U);
  const auto rd = static_cast<std::uint8_t>((word >> 11) & 31U);
  const auto sa = (word >> 6) & 31U;
  const auto imm = word & 0xffffU;
  auto set3 = [&](EeOpcode opcode, Operand a, Operand b, Operand c) {
    // Operands follow the canonical IR schema rather than raw bit-field order.
    // Remaining capacity stays zero for deterministic
    // verification/serialization.
    out.opcode = opcode;
    out.operands = {a, b, c};
    out.operand_count = 3;
  };
  auto reserved = [&] {
    // Only recognized classes can fail fixed-field validation. An uncovered
    // word remains Unsupported, which must not manufacture a guest RI fault.
    return failure(
        DecodeError{DecodeErrorKind::reserved_encoding, pc, word,
                    "Nonzero fixed field in a supported EE encoding"});
  };
  if (primary == 28 ||
      (primary == 0 && ((word & 63U) == 0x28 || (word & 63U) == 0x29)) ||
      (primary == 1 && (rt == 24 || rt == 25)))
    for (const auto &info : ee_mmi_registry) {
      if ((word & info.selection_mask) != info.encoding)
        continue;
      if ((word & info.mask) != info.encoding)
        return reserved();
      out.opcode = info.opcode;
      const bool scalar_bank =
          info.opcode == EeOpcode::MFHI1 || info.opcode == EeOpcode::MFLO1 ||
          info.opcode == EeOpcode::MTHI1 || info.opcode == EeOpcode::MTLO1 ||
          info.opcode == EeOpcode::DIV1 || info.opcode == EeOpcode::DIVU1;
      switch (info.schema) {
      case EeMmiSchema::rrr:
        if (info.opcode == EeOpcode::PSLLVW ||
            info.opcode == EeOpcode::PSRLVW || info.opcode == EeOpcode::PSRAVW)
          set3(info.opcode, reg(rd, 128), reg(rt, 128), reg(rs, 128));
        else
          set3(info.opcode, reg(rd, 128), reg(rs, 128), reg(rt, 128));
        break;
      case EeMmiSchema::scalar:
        set3(info.opcode, reg(rd, 64), reg(rs, 32), reg(rt, 32));
        break;
      case EeMmiSchema::unary:
        out.operands[0] = reg(rd, info.opcode == EeOpcode::PLZCW ? 64 : 128);
        out.operands[1] = reg(info.opcode == EeOpcode::PLZCW ? rs : rt,
                              info.opcode == EeOpcode::PLZCW ? 64 : 128);
        out.operand_count = 2;
        break;
      case EeMmiSchema::read:
      case EeMmiSchema::sread:
        out.operands[0] = reg(
            rd, scalar_bank || info.schema == EeMmiSchema::sread ? 64 : 128);
        out.operand_count = 1;
        break;
      case EeMmiSchema::write:
      case EeMmiSchema::swrite:
        out.operands[0] = reg(
            rs, scalar_bank || info.schema == EeMmiSchema::swrite ? 64 : 128);
        out.operand_count = 1;
        break;
      case EeMmiSchema::div:
        out.operands[0] = reg(rs, scalar_bank ? 32 : 128);
        out.operands[1] = reg(rt, scalar_bank ? 32 : 128);
        out.operand_count = 2;
        break;
      case EeMmiSchema::shift:
        set3(info.opcode, reg(rd, 128), reg(rt, 128), unsigned_imm(sa, 5));
        break;
      case EeMmiSchema::simm:
        out.operands[0] = reg(rs, 32);
        out.operands[1] = unsigned_imm(imm);
        out.operand_count = 2;
        break;
      }
      return out;
    }
  if (primary == 28 &&
      (((word & 63U) == 0x30 && sa > 4) || ((word & 63U) == 0x31 && sa != 0)))
    return reserved();
  switch (primary) {
  case 0:
    switch (word & 63U) {
    case 0:
    case 2:
    case 3:
      // The zero word stays SLL r0,r0,0; aliases do not get separate opcodes.
      if (rs != 0)
        return reserved();
      set3((word & 63U) == 0   ? EeOpcode::SLL
           : (word & 63U) == 2 ? EeOpcode::SRL
                               : EeOpcode::SRA,
           reg(rd, 64), reg(rt, 32), unsigned_imm(sa, 5));
      return out;
    case 4:
    case 6:
    case 7:
    case 0x14:
    case 0x16:
    case 0x17:
      if (sa != 0)
        return reserved();
      set3((word & 63U) == 4      ? EeOpcode::SLLV
           : (word & 63U) == 6    ? EeOpcode::SRLV
           : (word & 63U) == 7    ? EeOpcode::SRAV
           : (word & 63U) == 0x14 ? EeOpcode::DSLLV
           : (word & 63U) == 0x16 ? EeOpcode::DSRLV
                                  : EeOpcode::DSRAV,
           reg(rd, 64), reg(rt, (word & 63U) < 8 ? 32 : 64), reg(rs, 64));
      return out;
    case 0x38:
    case 0x3a:
    case 0x3b:
    case 0x3c:
    case 0x3e:
    case 0x3f:
      // R5900 dispatch ignores rs for these immediate shifts, as do Play!
      // and PCSX2. Constant pools may deliberately execute into a return.
      // Keep the encoded sa; DS*32 adds32 during execution.
      set3((word & 63U) == 0x38   ? EeOpcode::DSLL
           : (word & 63U) == 0x3a ? EeOpcode::DSRL
           : (word & 63U) == 0x3b ? EeOpcode::DSRA
           : (word & 63U) == 0x3c ? EeOpcode::DSLL32
           : (word & 63U) == 0x3e ? EeOpcode::DSRL32
                                  : EeOpcode::DSRA32,
           reg(rd, 64), reg(rt, 64), unsigned_imm(sa, 5));
      return out;
    case 0x0a:
    case 0x0b:
      if (sa != 0)
        return reserved();
      set3((word & 63U) == 0x0a ? EeOpcode::MOVZ : EeOpcode::MOVN, reg(rd, 64),
           reg(rs, 64), reg(rt, 64));
      return out;
    case 0x10:
    case 0x12:
      if (rs != 0 || rt != 0 || sa != 0)
        return reserved();
      out.opcode = (word & 63U) == 0x10 ? EeOpcode::MFHI : EeOpcode::MFLO;
      out.operands[0] = reg(rd, 64);
      out.operand_count = 1;
      return out;
    case 0x11:
    case 0x13:
    case 0x29:
      if (rt != 0 || rd != 0 || sa != 0)
        return reserved();
      out.opcode = (word & 63U) == 0x11   ? EeOpcode::MTHI
                   : (word & 63U) == 0x29 ? EeOpcode::MTSA
                                          : EeOpcode::MTLO;
      out.operands[0] = reg(rs, 64);
      out.operand_count = 1;
      return out;
    case 0x18:
    case 0x19:
      if (sa != 0)
        return reserved();
      set3((word & 63U) == 0x18 ? EeOpcode::MULT : EeOpcode::MULTU, reg(rd, 64),
           reg(rs, 32), reg(rt, 32));
      return out;
    case 0x1a:
    case 0x1b:
      if (rd != 0 || sa != 0)
        return reserved();
      out.opcode = (word & 63U) == 0x1a ? EeOpcode::DIV : EeOpcode::DIVU;
      out.operands[0] = reg(rs, 32);
      out.operands[1] = reg(rt, 32);
      out.operand_count = 2;
      return out;
    case 8:
      if (word & 0x001fffc0U)
        return reserved(); // rt, rd and sa are fixed zero.
      out.opcode = EeOpcode::JR;
      out.operands[0] = reg(rs, 64);
      out.operand_count = 1;
      return out;
    case 9:
      if (rt != 0 || sa != 0)
        return reserved();
      out.opcode = EeOpcode::JALR;
      out.operands[0] = reg(rd, 64);
      out.operands[1] = reg(rs, 64);
      out.operand_count = 2;
      return out;
    case 0x30:
    case 0x31:
    case 0x32:
    case 0x33:
    case 0x36:
    case 0x34:
      // TEQ's ten-bit software code occupies rd/sa, not fixed-zero fields.
      set3((word & 63U) == 0x30   ? EeOpcode::TGE
           : (word & 63U) == 0x31 ? EeOpcode::TGEU
           : (word & 63U) == 0x32 ? EeOpcode::TLT
           : (word & 63U) == 0x33 ? EeOpcode::TLTU
           : (word & 63U) == 0x36 ? EeOpcode::TNE
                                  : EeOpcode::TEQ,
           reg(rs, 64), reg(rt, 64), unsigned_imm((word >> 6) & 0x3ffU, 10));
      return out;
    case 0x0f:
      if (word & 0x03fff800U)
        return reserved();
      out.opcode = sa & 16U ? EeOpcode::SYNC_P : EeOpcode::SYNC_L;
      out.operands[0] = unsigned_imm(sa, 5);
      out.operand_count = 1;
      return out;
    case 0x0c:
    case 0x0d:
      // All bits 25:6 are code20, not fixed register fields. The kernel
      // service selector in r3 is runtime state, not an encoded operand.
      out.opcode = (word & 63U) == 0x0c ? EeOpcode::SYSCALL : EeOpcode::BREAK;
      out.operands[0] = unsigned_imm((word >> 6) & 0xfffffU, 20);
      out.operand_count = 1;
      return out;
    case 0x20:
    case 0x22:
    case 0x2c:
    case 0x2e:
    case 0x21:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x26:
    case 0x27:
    case 0x2a:
    case 0x2b:
    case 0x2d:
    case 0x2f: {
      if (sa != 0)
        return reserved();
      const auto fn = word & 63U;
      const auto op = fn == 0x20   ? EeOpcode::ADD
                      : fn == 0x22 ? EeOpcode::SUB
                      : fn == 0x2c ? EeOpcode::DADD
                      : fn == 0x2e ? EeOpcode::DSUB
                      : fn == 0x21 ? EeOpcode::ADDU
                      : fn == 0x23 ? EeOpcode::SUBU
                      : fn == 0x24 ? EeOpcode::AND
                      : fn == 0x25 ? EeOpcode::OR
                      : fn == 0x26 ? EeOpcode::XOR
                      : fn == 0x27 ? EeOpcode::NOR
                      : fn == 0x2a ? EeOpcode::SLT
                      : fn == 0x2b ? EeOpcode::SLTU
                      : fn == 0x2d ? EeOpcode::DADDU
                                   : EeOpcode::DSUBU;
      const auto width =
          fn == 0x20 || fn == 0x21 || fn == 0x22 || fn == 0x23 ? 32 : 64;
      set3(op, reg(rd, 64), reg(rs, width), reg(rt, width));
      return out;
    }
    default:
      break;
    }
    break;
  case 1:
    switch (rt) {
    case 0:
      out.opcode = EeOpcode::BLTZ;
      break;
    case 1:
      out.opcode = EeOpcode::BGEZ;
      break;
    case 2:
      out.opcode = EeOpcode::BLTZL;
      break;
    case 3:
      out.opcode = EeOpcode::BGEZL;
      break;
    case 16:
      out.opcode = EeOpcode::BLTZAL;
      break;
    case 17:
      out.opcode = EeOpcode::BGEZAL;
      break;
    case 18:
      out.opcode = EeOpcode::BLTZALL;
      break;
    case 19:
      out.opcode = EeOpcode::BGEZALL;
      break;
    case 8:
      out.opcode = EeOpcode::TGEI;
      break;
    case 9:
      out.opcode = EeOpcode::TGEIU;
      break;
    case 10:
      out.opcode = EeOpcode::TLTI;
      break;
    case 11:
      out.opcode = EeOpcode::TLTIU;
      break;
    case 12:
      out.opcode = EeOpcode::TEQI;
      break;
    case 14:
      out.opcode = EeOpcode::TNEI;
      break;
    default:
      return failure(
          DecodeError{DecodeErrorKind::unsupported_encoding, pc, word,
                      "Encoding is outside the current EE decoder coverage"});
    }
    out.operands[0] = reg(rs, 64);
    out.operands[1] =
        ee_is_trap(out.opcode)
            ? signed_imm(imm)
            : target(pc + 4U + static_cast<std::uint32_t>(signed16(imm) * 4));
    out.operand_count = 2;
    return out;
  case 16:
    if (rs == 8) {
      if (rt > 3)
        return reserved();
      out.opcode = rt == 0   ? EeOpcode::BC0F
                   : rt == 1 ? EeOpcode::BC0T
                   : rt == 2 ? EeOpcode::BC0FL
                             : EeOpcode::BC0TL;
      out.operands[0] =
          target(pc + 4U + static_cast<std::uint32_t>(signed16(imm) * 4));
      out.operand_count = 1;
      return out;
    }
    if (rs == 0 || rs == 4) {
      const auto low = word & 0x7ffU;
      // Debug/performance transfers share rs with MFC0/MTC0 but have
      // separate selectors. Legal uncovered operations are not faults.
      if ((rd == 24 && low >= 2 && low <= 7) ||
          (rd == 25 && (low == 1 || low == 3)))
        break;
      if (word & 0x7ffU)
        return reserved();
      out.opcode = rs == 0 ? EeOpcode::MFC0 : EeOpcode::MTC0;
      out.operands[0] = reg(rt, rs == 0 ? 64 : 32);
      out.operands[1] = {OperandKind::reg, RegisterBank::ee_cop0, rd, 32, 0};
      out.operand_count = 2;
      return out;
    }
    if (rs == 16 && ((word & 63U) == 0x38 || (word & 63U) == 0x39 ||
                     (word & 63U) == 0x18)) {
      if (word & 0x001fffc0U)
        return reserved();
      out.opcode = (word & 63U) == 0x38   ? EeOpcode::EI
                   : (word & 63U) == 0x39 ? EeOpcode::DI
                                          : EeOpcode::ERET;
      return out;
    }
    if (rs == 16 && (word & 63U) == 2) {
      if (word != 0x42000002U)
        return reserved();
      out.opcode = EeOpcode::TLBWI;
      return out;
    }
    break;
  case 17:
    // COP1 register transfers retain raw bits. Arithmetic normalization belongs
    // to the selected execution profile, not decoding or operand formatting.
    if (rs == 8) {
      if (rt > 3)
        return reserved();
      constexpr EeOpcode branches[]{EeOpcode::BC1F, EeOpcode::BC1T,
                                    EeOpcode::BC1FL, EeOpcode::BC1TL};
      out.opcode = branches[rt];
      out.operands[0] =
          target(pc + 4U + static_cast<std::uint32_t>(signed16(imm) * 4));
      out.operand_count = 1;
      return out;
    }
    if (rs == 0 || rs == 4 || rs == 2 || rs == 6) {
      if (word & 0x7ffU)
        return reserved();
      const bool control = rs == 2 || rs == 6;
      if (control && (rd != 31 && (rs != 2 || rd != 0)))
        return reserved();
      out.opcode = rs == 0   ? EeOpcode::MFC1
                   : rs == 4 ? EeOpcode::MTC1
                   : rs == 2 ? EeOpcode::CFC1
                             : EeOpcode::CTC1;
      out.operands[0] = reg(rt, (rs == 0 || rs == 2) ? 64 : 32);
      out.operands[1] = {OperandKind::reg,
                         control ? RegisterBank::ee_fcr : RegisterBank::ee_fpr,
                         rd, 32, 0};
      out.operand_count = 2;
      return out;
    }
    if (rs == 20 && (word & 63U) == 0x20) {
      // CVT.S.W consumes integer bits held in an FPR. Bank and width describe
      // storage here; interpreting those bits numerically belongs to execution.
      if (rt)
        return reserved();
      out.opcode = EeOpcode::CVT_S_W;
      out.operands[0] = {OperandKind::reg, RegisterBank::ee_fpr,
                         static_cast<std::uint8_t>(sa), 32, 0};
      out.operands[1] = {OperandKind::reg, RegisterBank::ee_fpr, rd, 32, 0};
      out.operand_count = 2;
      return out;
    }
    if (rs == 16) {
      const auto f = [](unsigned n) -> Operand {
        return {OperandKind::reg, RegisterBank::ee_fpr,
                static_cast<std::uint8_t>(n), 32, 0};
      };
      const auto fn = word & 63U;
      EeOpcode op;
      switch (fn) {
      case 0:
        op = EeOpcode::ADD_S;
        break;
      case 1:
        op = EeOpcode::SUB_S;
        break;
      case 2:
        op = EeOpcode::MUL_S;
        break;
      case 3:
        op = EeOpcode::DIV_S;
        break;
      case 4:
        op = EeOpcode::SQRT_S;
        break;
      case 5:
        op = EeOpcode::ABS_S;
        break;
      case 6:
        op = EeOpcode::MOV_S;
        break;
      case 7:
        op = EeOpcode::NEG_S;
        break;
      case 0x16:
        op = EeOpcode::RSQRT_S;
        break;
      case 0x18:
        op = EeOpcode::ADDA_S;
        break;
      case 0x19:
        op = EeOpcode::SUBA_S;
        break;
      case 0x1a:
        op = EeOpcode::MULA_S;
        break;
      case 0x1c:
        op = EeOpcode::MADD_S;
        break;
      case 0x1d:
        op = EeOpcode::MSUB_S;
        break;
      case 0x1e:
        op = EeOpcode::MADDA_S;
        break;
      case 0x1f:
        op = EeOpcode::MSUBA_S;
        break;
      case 0x24:
        op = EeOpcode::CVT_W_S;
        break;
      case 0x28:
        op = EeOpcode::MAX_S;
        break;
      case 0x29:
        op = EeOpcode::MIN_S;
        break;
      case 0x30:
        op = EeOpcode::C_F_S;
        break;
      case 0x32:
        op = EeOpcode::C_EQ_S;
        break;
      case 0x34:
        op = EeOpcode::C_LT_S;
        break;
      case 0x36:
        op = EeOpcode::C_LE_S;
        break;
      default:
        return failure(DecodeError{DecodeErrorKind::unsupported_encoding, pc,
                                   word, "Uncovered COP1 operation"});
      }
      out.opcode = op;
      if (fn >= 0x30 || fn == 0x18 || fn == 0x19 || fn == 0x1a || fn == 0x1e ||
          fn == 0x1f) {
        if (sa)
          return reserved();
        out.operands = {f(rd), f(rt)};
        out.operand_count = 2;
      } else if (fn == 4) {
        if (rd)
          return reserved();
        out.operands = {f(sa), f(rt)};
        out.operand_count = 2;
      } else if (fn == 5 || fn == 6 || fn == 7 || fn == 0x24) {
        if (rt)
          return reserved();
        out.operands = {f(sa), f(rd)};
        out.operand_count = 2;
      } else
        set3(op, f(sa), f(rd), f(rt));
      return out;
    }
    break;
  case 18: {
    auto vf = [&](unsigned index, unsigned mask) -> Operand {
      return {OperandKind::reg,
              RegisterBank::vu0_vf,
              static_cast<std::uint8_t>(index),
              128,
              0,
              static_cast<std::uint8_t>(mask)};
    };
    auto vi = [&](unsigned index) -> Operand {
      return {OperandKind::reg, RegisterBank::vu0_vi,
              static_cast<std::uint8_t>(index), 16, 0};
    };
    if (rs == 1 || rs == 2 || rs == 5 || rs == 6) {
      // Bit 0 is the interlock operand for these transfers, not a fixed bit.
      // Execution decides which controls the synchronous profile supports.
      if (word & 0x7feU)
        return reserved();
      const bool control = rs == 2 || rs == 6;
      out.opcode = rs == 1   ? EeOpcode::QMFC2
                   : rs == 2 ? EeOpcode::CFC2
                   : rs == 5 ? EeOpcode::QMTC2
                             : EeOpcode::CTC2;
      set3(out.opcode, reg(rt, control ? (rs == 2 ? 64 : 32) : 128),
           control ? Operand{OperandKind::reg, RegisterBank::vu0_ccr, rd, 32, 0}
                   : vf(rd, 15),
           unsigned_imm(word & 1, 1));
      return out;
    }
    if (!(rs & 16))
      break;
    if ((word & 63U) == 0x39) {
      if (word != 0x4a00d839U)
        return reserved();
      out.opcode = EeOpcode::VCALLMSR;
      out.operands[0] = {OperandKind::reg, RegisterBank::vu0_ccr, 27, 32, 0};
      out.operand_count = 1;
      return out;
    }
    if ((word & 63U) == 0x38) {
      if (rs != 16)
        return reserved();
      out.opcode = EeOpcode::VCALLMS;
      out.operands[0] = unsigned_imm((word >> 6) & 0x7fffU, 15);
      out.operand_count = 1;
      return out;
    }
    const unsigned mask = rs & 15;
    const Operand lanes{OperandKind::lane_mask, RegisterBank::none, 0, 4, mask};
    const auto function = word & 63U;
    if (function >= 0x1c && function <= 0x27) {
      if (rt)
        return reserved();
      out.opcode = function == 0x1c
                       ? EeOpcode::VMULQ
                       : static_cast<EeOpcode>(0x010000da + function - 0x1c);
      const Operand scalar{
          OperandKind::reg, RegisterBank::vu0_ccr,
          static_cast<std::uint8_t>(
              ee_vu_macro_component(out.opcode) == 5 ? 21 : 22),
          32, 0};
      set3(out.opcode, vf(sa, mask), vf(rd, mask), scalar);
      out.operands[3] = lanes;
      out.operand_count = 4;
      return out;
    }
    if (function < 0x1c) {
      // BC selects ft independently of the destination mask. Retain that
      // read footprint in the source operand, without enlarging wire records.
      out.opcode = static_cast<EeOpcode>(0x010000aa + function);
      set3(out.opcode, vf(sa, mask), vf(rd, mask),
           vf(rt, 8u >> (function & 3)));
      out.operands[3] = lanes;
      out.operand_count = 4;
      return out;
    }
    if (function == 0x30 || function == 0x31 || function == 0x34 ||
        function == 0x35) {
      if (mask || rt > 15 || rd > 15 || sa > 15)
        return reserved();
      set3(function == 0x30   ? EeOpcode::VIADD
           : function == 0x31 ? EeOpcode::VISUB
           : function == 0x34 ? EeOpcode::VIAND
                              : EeOpcode::VIOR,
           vi(sa), vi(rd), vi(rt));
      return out;
    }
    if (function == 0x28 || function == 0x29 || function == 0x2a ||
        function == 0x2b || function == 0x2c || function == 0x2d ||
        function == 0x2f) {
      set3(function == 0x28   ? EeOpcode::VADD
           : function == 0x29 ? EeOpcode::VMADD
           : function == 0x2a ? EeOpcode::VMUL
           : function == 0x2b ? EeOpcode::VMAX
           : function == 0x2c ? EeOpcode::VSUB
           : function == 0x2d ? EeOpcode::VMSUB
                              : EeOpcode::VMINI,
           vf(sa, mask), vf(rd, mask), vf(rt, mask));
      out.operands[3] = lanes;
      out.operand_count = 4;
      return out;
    }
    const auto extended = word & 0x7ffU;
    if (function == 0x32) {
      if (mask || rt > 15 || rd > 15)
        return reserved();
      const auto raw = (word >> 6) & 31u;
      const auto immediate =
          static_cast<std::int32_t>(raw) - ((raw & 16) ? 32 : 0);
      set3(EeOpcode::VIADDI, vi(rt), vi(rd),
           Operand{OperandKind::signed_immediate, RegisterBank::none, 0, 5,
                   static_cast<std::uint64_t>(
                       static_cast<std::int64_t>(immediate))});
      return out;
    }
    if (extended == 0x37c || extended == 0x37e || extended == 0x37f ||
        extended == 0x3fd || extended == 0x3fe) {
      const bool store = extended == 0x37f;
      if ((store ? rt : rd) > 15 || (extended == 0x3fe && rt > 15))
        return reserved();
      out.opcode = extended == 0x37c   ? EeOpcode::VLQI
                   : extended == 0x37e ? EeOpcode::VLQD
                   : store             ? EeOpcode::VSQD
                   : extended == 0x3fd ? EeOpcode::VMFIR
                                       : EeOpcode::VILWR;
      set3(out.opcode, extended == 0x3fe ? vi(rt) : vf(store ? rd : rt, mask),
           vi(store ? rt : rd), lanes);
      return out;
    }
    if (extended == 0x3fc || extended == 0x43e || extended == 0x43f) {
      const auto component = (word >> 21) & 3u;
      if ((word & (3u << 23)) || (extended == 0x3fc ? rt > 15 : rt != 0))
        return reserved();
      const Operand scalar{OperandKind::reg,
                           RegisterBank::vu0_vf,
                           static_cast<std::uint8_t>(rd),
                           32,
                           0,
                           static_cast<std::uint8_t>(8u >> component)};
      const Operand selector{OperandKind::component, RegisterBank::none, 0, 2,
                             component};
      if (extended == 0x3fc)
        set3(EeOpcode::VMTIR, vi(rt), scalar, selector);
      else {
        out.opcode = extended == 0x43e ? EeOpcode::VRINIT : EeOpcode::VRXOR;
        out.operands[0] = scalar;
        out.operands[1] = selector;
        out.operand_count = 2;
      }
      return out;
    }
    if (extended == 0x43c || extended == 0x43d) {
      if (rd)
        return reserved();
      out.opcode = extended == 0x43c ? EeOpcode::VRNEXT : EeOpcode::VRGET;
      out.operands[0] = vf(rt, mask);
      out.operands[1] = lanes;
      out.operand_count = 2;
      return out;
    }
    if (extended == 0x1ff) {
      if (mask != 14)
        return reserved();
      const Operand w{OperandKind::reg,
                      RegisterBank::vu0_vf,
                      static_cast<std::uint8_t>(rt),
                      32,
                      0,
                      1};
      set3(EeOpcode::VCLIP, vf(rd, 14), w, lanes);
      return out;
    }
    if (extended == 0x1fd || (extended & ~3u) == 0x13c ||
        (extended & ~3u) == 0x17c || extended == 0x33c || extended == 0x33d) {
      out.opcode =
          extended == 0x1fd   ? EeOpcode::VABS
          : extended == 0x33c ? EeOpcode::VMOVE
          : extended == 0x33d
              ? EeOpcode::VMR32
              : static_cast<EeOpcode>(
                    ((extended & ~3u) == 0x13c ? 0x010000f7 : 0x010000f3) +
                    (extended & 3));
      auto source = vf(rd, mask);
      if (extended == 0x33d) {
        // MR32 consumes y/z/w/x for destination x/y/z/w. Encode that read
        // footprint separately from its explicit destination mask.
        source.lane_mask =
            static_cast<std::uint8_t>(((mask >> 1) | (mask << 3)) & 15u);
      }
      set3(out.opcode, vf(rt, mask), source, lanes);
      return out;
    }
    if (extended == 0x2ff) {
      if (word != 0x4a0002ff)
        return reserved();
      out.opcode = EeOpcode::VNOP;
      return out;
    }
    if (extended == 0x2fe || function == 0x2e) {
      if (mask != 14)
        return reserved();
      if (extended == 0x2fe)
        set3(EeOpcode::VOPMULA, vf(rd, 14), vf(rt, 14), lanes);
      else {
        set3(EeOpcode::VOPMSUB, vf(sa, 14), vf(rd, 14), vf(rt, 14));
        out.operands[3] = lanes;
        out.operand_count = 4;
      }
      return out;
    }
    if (extended >= 0x3bc && extended <= 0x3bf) {
      const auto fsf = (word >> 21) & 3u, ftf = (word >> 23) & 3u;
      if ((extended == 0x3bd && (rd || fsf)) ||
          (extended == 0x3bf && (rd || rt || fsf || ftf)))
        return reserved();
      out.opcode = extended == 0x3bc   ? EeOpcode::VDIV
                   : extended == 0x3bd ? EeOpcode::VSQRT
                   : extended == 0x3be ? EeOpcode::VRSQRT
                                       : EeOpcode::VWAITQ;
      if (extended == 0x3bf)
        return out;
      auto scalar_vf = [](std::uint32_t index, std::uint32_t component) {
        return Operand{OperandKind::reg,
                       RegisterBank::vu0_vf,
                       static_cast<std::uint8_t>(index),
                       32,
                       0,
                       static_cast<std::uint8_t>(8u >> component)};
      };
      auto lane = [](std::uint32_t component) {
        return Operand{OperandKind::component, RegisterBank::none, 0, 2,
                       component};
      };
      // The Q destination is implicit. Components expose scalar dependencies
      // independently of the vector-mask operand used by other macro families.
      if (extended != 0x3bd) {
        out.operands[out.operand_count++] = scalar_vf(rd, fsf);
        out.operands[out.operand_count++] = lane(fsf);
      }
      out.operands[out.operand_count++] = scalar_vf(rt, ftf);
      out.operands[out.operand_count++] = lane(ftf);
      return out;
    }
    if (extended == 0x1fc || extended == 0x1fe ||
        (extended >= 0x23c && extended <= 0x23f) ||
        (extended >= 0x27c && extended <= 0x27f)) {
      if (rt)
        return reserved();
      const auto index = extended == 0x1fc   ? 12u
                         : extended == 0x1fe ? 13u
                         : extended <= 0x23f ? 14u + extended - 0x23c
                                             : 18u + extended - 0x27c;
      out.opcode = static_cast<EeOpcode>(0x010000da + index);
      // The fixed-zero ft field does not encode a VF read. CCR21/22 expose
      // the shared I/Q dependency while retaining existing wire bank meanings.
      const Operand scalar{
          OperandKind::reg, RegisterBank::vu0_ccr,
          static_cast<std::uint8_t>(
              ee_vu_macro_component(out.opcode) == 5 ? 21 : 22),
          32, 0};
      set3(out.opcode, vf(rd, mask), scalar, lanes);
      return out;
    }
    const auto broadcast_acc = extended & ~3u;
    if (broadcast_acc == 0x3c || broadcast_acc == 0x7c ||
        broadcast_acc == 0xbc || broadcast_acc == 0xfc ||
        broadcast_acc == 0x1bc) {
      const auto group =
          broadcast_acc == 0x1bc ? 4u : (broadcast_acc - 0x3c) / 64;
      out.opcode =
          static_cast<EeOpcode>(0x010000c6 + group * 4 + (extended & 3));
      set3(out.opcode, vf(rd, mask), vf(rt, 8u >> (extended & 3)), lanes);
      return out;
    }
    if (extended == 0x2bc || extended == 0x2fc || extended == 0x2be ||
        extended == 0x2bd || extended == 0x2fd) {
      // ACC is implicit: bits10:6 are opcode extension, not a VF fd operand.
      set3(extended == 0x2bc   ? EeOpcode::VADDA
           : extended == 0x2fc ? EeOpcode::VSUBA
           : extended == 0x2be ? EeOpcode::VMULA
           : extended == 0x2bd ? EeOpcode::VMADDA
                               : EeOpcode::VMSUBA,
           vf(rd, mask), vf(rt, mask), lanes);
      return out;
    }
    if ((word & 0x7ffU) == 0x37d) {
      if (rt > 15)
        return reserved();
      set3(EeOpcode::VSQI, vf(rd, mask), vi(rt), lanes);
      return out;
    }
    if ((word & 0x7ffU) == 0x3ff) {
      if (rt > 15 || rd > 15)
        return reserved();
      set3(EeOpcode::VISWR, vi(rt), vi(rd), lanes);
      return out;
    }
    break;
  }
  case 2:
  case 3:
    // The jump region comes from PC+4, including wraparound at its boundary.
    // A target operand is a guest address, never a native function pointer.
    out.opcode = primary == 2 ? EeOpcode::J : EeOpcode::JAL;
    out.operands[0] =
        target(((pc + 4U) & 0xf0000000U) | ((word & 0x03ffffffU) << 2));
    out.operand_count = 1;
    return out;
  case 4:
  case 5:
  case 20:
  case 21: {
    // Conversion of a negative displacement to unsigned gives defined modulo
    // arithmetic.
    const auto displacement = static_cast<std::uint32_t>(signed16(imm) * 4);
    set3(primary == 4    ? EeOpcode::BEQ
         : primary == 5  ? EeOpcode::BNE
         : primary == 20 ? EeOpcode::BEQL
                         : EeOpcode::BNEL,
         reg(rs, 64), reg(rt, 64), target(pc + 4U + displacement));
    return out;
  }
  case 6:
  case 7:
  case 22:
  case 23:
    if (rt != 0)
      return reserved();
    out.opcode = primary == 6    ? EeOpcode::BLEZ
                 : primary == 7  ? EeOpcode::BGTZ
                 : primary == 22 ? EeOpcode::BLEZL
                                 : EeOpcode::BGTZL;
    out.operands[0] = reg(rs, 64);
    out.operands[1] =
        target(pc + 4U + static_cast<std::uint32_t>(signed16(imm) * 4));
    out.operand_count = 2;
    return out;
  case 8:
    set3(EeOpcode::ADDI, reg(rt, 64), reg(rs, 32), signed_imm(imm));
    return out;
  case 11:
    // SLTIU compares unsigned values but sign-extends its immediate. Operand
    // signedness describes extension, not the comparison's signedness.
    set3(EeOpcode::SLTIU, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 14:
    set3(EeOpcode::XORI, reg(rt, 64), reg(rs, 64), unsigned_imm(imm));
    return out;
  case 24:
    set3(EeOpcode::DADDI, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 25:
    set3(EeOpcode::DADDIU, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 30:
    set3(EeOpcode::LQ, reg(rt, 128), reg(rs, 64), signed_imm(imm));
    return out;
  case 31:
    set3(EeOpcode::SQ, reg(rt, 128), reg(rs, 64), signed_imm(imm));
    return out;
  case 33:
    set3(EeOpcode::LH, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 36:
    set3(EeOpcode::LBU, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 37:
    set3(EeOpcode::LHU, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 26:
    set3(EeOpcode::LDL, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 27:
    set3(EeOpcode::LDR, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 34:
    set3(EeOpcode::LWL, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 38:
    set3(EeOpcode::LWR, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 44:
    set3(EeOpcode::SDL, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 45:
    set3(EeOpcode::SDR, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 42:
    set3(EeOpcode::SWL, reg(rt, 32), reg(rs, 64), signed_imm(imm));
    return out;
  case 46:
    set3(EeOpcode::SWR, reg(rt, 32), reg(rs, 64), signed_imm(imm));
    return out;
  case 39:
    set3(EeOpcode::LWU, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 41:
    set3(EeOpcode::SH, reg(rt, 16), reg(rs, 64), signed_imm(imm));
    return out;
  case 49:
  case 57:
    set3(primary == 49 ? EeOpcode::LWC1 : EeOpcode::SWC1,
         Operand{OperandKind::reg, RegisterBank::ee_fpr, rt, 32, 0},
         reg(rs, 64), signed_imm(imm));
    return out;
  case 55:
    set3(EeOpcode::LD, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 54:
  case 62:
    set3(primary == 54 ? EeOpcode::LQC2 : EeOpcode::SQC2,
         Operand{OperandKind::reg, RegisterBank::vu0_vf, rt, 128, 0, 15},
         reg(rs, 64), signed_imm(imm));
    return out;
  case 63:
    set3(EeOpcode::SD, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 9:
    set3(EeOpcode::ADDIU, reg(rt, 64), reg(rs, 32), signed_imm(imm));
    return out;
  case 10:
    set3(EeOpcode::SLTI, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 12:
    set3(EeOpcode::ANDI, reg(rt, 64), reg(rs, 64), unsigned_imm(imm));
    return out;
  case 13:
    set3(EeOpcode::ORI, reg(rt, 64), reg(rs, 64), unsigned_imm(imm));
    return out;
  case 15:
    if (rs != 0)
      return reserved();
    out.opcode = EeOpcode::LUI;
    out.operands[0] = reg(rt, 64);
    out.operands[1] = unsigned_imm(imm);
    out.operand_count = 2;
    return out;
  case 32:
    set3(EeOpcode::LB, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 35:
    set3(EeOpcode::LW, reg(rt, 64), reg(rs, 64), signed_imm(imm));
    return out;
  case 43:
    set3(EeOpcode::SW, reg(rt, 32), reg(rs, 64), signed_imm(imm));
    return out;
  case 47:
    set3(EeOpcode::CACHE, unsigned_imm(rt, 5), reg(rs, 64), signed_imm(imm));
    return out;
  case 40:
    set3(EeOpcode::SB, reg(rt, 8), reg(rs, 64), signed_imm(imm));
    return out;
  default:
    break;
  }
  // This is a coverage gap, not proof of a ReservedInstruction guest exception.
  return failure(
      DecodeError{DecodeErrorKind::unsupported_encoding, pc, word,
                  "Encoding is outside the current EE decoder coverage"});
}

Result<DecodedInstruction, DecodeError>
decode_ee_bytes(std::span<const std::byte> bytes, std::uint32_t pc) noexcept {
  // Consume one word only; callers decide how trailing bytes/ranges are
  // handled. Explicit byte assembly accepts host-unaligned input without
  // aliasing casts.
  if (bytes.size() < 4)
    return failure(DecodeError{DecodeErrorKind::truncated_input, pc, 0,
                               "An EE instruction requires four bytes"});
  std::uint32_t word = 0;
  for (unsigned i = 0; i < 4; ++i)
    word |= std::to_integer<std::uint32_t>(bytes[i]) << (8U * i);
  return decode_ee_word(word, pc);
}

std::string format_ee_instruction(const DecodedInstruction &instruction) {
  // Format canonical decoded records, preserving real opcodes rather than
  // reconstructing aliases such as nop/move/li from operand coincidences.
  std::string text(ee_mnemonic(instruction.opcode));
  if (instruction.operand_count == 0)
    return text;
  text += ' ';
  const auto &operands = instruction.operands;
  if (instruction.opcode == EeOpcode::LB ||
      instruction.opcode == EeOpcode::LW ||
      instruction.opcode == EeOpcode::SB ||
      instruction.opcode == EeOpcode::SW ||
      instruction.opcode == EeOpcode::CACHE ||
      instruction.opcode == EeOpcode::LQ ||
      instruction.opcode == EeOpcode::SQ ||
      instruction.opcode == EeOpcode::SD ||
      instruction.opcode == EeOpcode::LD ||
      instruction.opcode == EeOpcode::LH ||
      instruction.opcode == EeOpcode::LDL ||
      instruction.opcode == EeOpcode::LDR ||
      instruction.opcode == EeOpcode::LWL ||
      instruction.opcode == EeOpcode::LWR ||
      instruction.opcode == EeOpcode::SDL ||
      instruction.opcode == EeOpcode::SDR ||
      instruction.opcode == EeOpcode::SWL ||
      instruction.opcode == EeOpcode::SWR ||
      instruction.opcode == EeOpcode::LWU ||
      instruction.opcode == EeOpcode::LHU ||
      instruction.opcode == EeOpcode::LBU ||
      instruction.opcode == EeOpcode::SH ||
      instruction.opcode == EeOpcode::LWC1 ||
      instruction.opcode == EeOpcode::SWC1 ||
      instruction.opcode == EeOpcode::LQC2 ||
      instruction.opcode == EeOpcode::SQC2)
    return text + print_operand(operands[0]) + ", " +
           print_operand(operands[2]) + "(" + print_operand(operands[1]) + ")";
  for (std::size_t i = 0; i < instruction.operand_count; ++i) {
    if (i != 0)
      text += ", ";
    text += print_operand(operands[i]);
  }
  return text;
}
} // namespace reemotion::ps2
