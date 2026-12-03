#include "reemotion/ps2/cop1.hpp"
#include "reemotion/platform/fp_environment.h"
#include <limits>
#pragma STDC FENV_ACCESS ON
#pragma STDC FP_CONTRACT OFF
#include "cop1_numeric.h"
namespace reemotion::ps2 {
namespace {
static_assert(sizeof(float) == 4 && sizeof(double) == 8 &&
              std::numeric_limits<float>::is_iec559);
} // namespace
const char *cop1_profile_name(Cop1Precision profile) noexcept {
  switch (profile) {
  case Cop1Precision::compatible:
    return "ee-cop1-host-saturating-v1";
  case Cop1Precision::fast:
    return "ee-cop1-host-nearest-v1";
  case Cop1Precision::accurate:
    return "ee-cop1-guard-truncating-v1";
  }
  return nullptr;
}
bool cop1_numeric_opcode(EeOpcode op) noexcept {
  switch (op) {
  case EeOpcode::MOV_S:
  case EeOpcode::ABS_S:
  case EeOpcode::NEG_S:
  case EeOpcode::C_F_S:
  case EeOpcode::C_EQ_S:
  case EeOpcode::C_LT_S:
  case EeOpcode::C_LE_S:
  case EeOpcode::MAX_S:
  case EeOpcode::MIN_S:
  case EeOpcode::CVT_W_S:
  case EeOpcode::CVT_S_W:
  case EeOpcode::ADD_S:
  case EeOpcode::SUB_S:
  case EeOpcode::MUL_S:
  case EeOpcode::DIV_S:
  case EeOpcode::SQRT_S:
  case EeOpcode::RSQRT_S:
  case EeOpcode::ADDA_S:
  case EeOpcode::SUBA_S:
  case EeOpcode::MULA_S:
  case EeOpcode::MADD_S:
  case EeOpcode::MSUB_S:
  case EeOpcode::MADDA_S:
  case EeOpcode::MSUBA_S:
    return true;
  default:
    return false;
  }
}
Result<Cop1Result, Cop1Error> evaluate_cop1(EeOpcode op, uint32_t fs,
                                            uint32_t ft, uint32_t acc,
                                            Cop1Precision profile) {
  // This adapter computes a value/flag delta without writing EE registers.
  // Reject unknown profiles/opcodes before entering the shared numeric core.
  if (!cop1_profile_name(profile))
    return failure(Cop1Error{Cop1ErrorKind::unsupported_profile,
                             "Unknown COP1 numeric profile"});
  if (!cop1_numeric_opcode(op))
    return failure(Cop1Error{Cop1ErrorKind::unsupported_opcode,
                             "Not a COP1 numeric operation"});
  platform::FloatingEnvironment host(static_cast<uint32_t>(profile));
  ReEmotionCop1ResultV1 result;
  // The same C numeric core is embedded into offline native code. Flags are
  // returned explicitly; the caller decides which EE cause/sticky bits to
  // merge.
  cop1_numeric(&result, static_cast<uint32_t>(op), fs, ft, acc,
               static_cast<uint32_t>(profile));
  return Cop1Result{result.bits, result.cause_mask, result.cause_value,
                    result.sticky_set};
}
} // namespace reemotion::ps2
