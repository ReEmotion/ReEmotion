#pragma once
#include "reemotion/ps2/ee_decode.hpp"

namespace reemotion::ps2 {
inline constexpr unsigned ee_cost_policy = 2;
// PCSX2-inspired estimates in eighths of an EE tick, not hardware latency.
// cost_key selects a family; opcode refines its multiplier/divider cost.
inline std::uint64_t ee_cost_fp8(EeOpcode opcode, std::uint32_t cost_key) {
  using O = EeOpcode;
  // Existing opcodes retain policy2 costs; appended MMI classes distinguish
  // packed ALU, multiply and divide work through their architectural registry.
  if (static_cast<std::uint32_t>(opcode) >=
      static_cast<std::uint32_t>(O::MADDU))
    if (const auto *mmi = ee_mmi_info(opcode))
      return mmi->cost_fp8;
  switch (opcode) {
  case O::MULT:
  case O::MADD:
  case O::MULTU:
  case O::MULT1:
  case O::MULTU1:
    return 16;
  case O::DIV:
  case O::DIVU:
  case O::DIV1:
  case O::DIVU1:
    return 112;
  case O::MUL_S:
  case O::MULA_S:
  case O::MADD_S:
  case O::MSUB_S:
  case O::MADDA_S:
  case O::MSUBA_S:
    return 32;
  case O::DIV_S:
  case O::SQRT_S:
    return 48;
  case O::RSQRT_S:
    return 64;
  case O::J:
  case O::JAL:
  case O::JR:
  case O::JALR:
    return 9;
  case O::POR:
  case O::PADDUW:
    return 14;
  default:
    return cost_key == 2 ? 14 : cost_key == 3 ? 11 : cost_key == 5 ? 7 : 9;
  }
}
} // namespace reemotion::ps2
