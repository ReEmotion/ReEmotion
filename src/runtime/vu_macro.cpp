#include "reemotion/runtime/vu_macro.hpp"
#include "reemotion/platform/fp_environment.h"
#include "vu_semantics.h"

namespace reemotion::runtime {
Result<void, VuMacroError>
execute_vu0_macro(std::span<std::byte> data, ReEmotionVuStateV7 &state,
                  std::uint32_t opcode, std::uint32_t destination,
                  std::uint32_t source, std::uint32_t target,
                  std::uint32_t mask) {
  auto fail = [](VuMacroErrorKind kind,
                 const char *message) -> Result<void, VuMacroError> {
    return failure(VuMacroError{kind, message});
  };
  if (data.size() != 4096 || !data.data())
    return fail(VuMacroErrorKind::invalid_memory,
                "VU0 DataMem must be 4096 bytes");
  const auto a = reinterpret_cast<std::uintptr_t>(data.data());
  const auto b = reinterpret_cast<std::uintptr_t>(&state);
  if (a <= b ? b - a < data.size() : a - b < sizeof(state))
    return fail(VuMacroErrorKind::invalid_memory,
                "VU state and DataMem must be disjoint");
  if (!vu_state_valid(&state))
    return fail(VuMacroErrorKind::invalid_state, "Invalid VU macro state");
  const auto kind = opcode & 255u;
  const bool q_operation =
      kind >= REEMOTION_VU_MACRO_DIV && kind <= REEMOTION_VU_MACRO_WAITQ;
  if (state.branch_pending || state.end_pending == 1 ||
      (state.q_ready && !q_operation) || state.flag_count)
    return fail(VuMacroErrorKind::unsupported,
                "VU macro execution requires stopped, drained state");
  if (mask > 15 || source > 31 || target > 31 || destination > 31)
    return fail(VuMacroErrorKind::unsupported, "Invalid VU macro operands");
  const auto selector = opcode >> 8;
  if (selector > 6 || (selector >= 5 && target))
    return fail(VuMacroErrorKind::unsupported, "Invalid VU macro scalar input");
  opcode &= 255;
  ReEmotionVuOperationV1 upper{}, lower{};
  auto operation =
      ReEmotionVuOperationV1{0,
                             destination,
                             source,
                             target,
                             mask,
                             selector >= 5 ? selector
                             : selector    ? selector - 1
                                           : REEMOTION_VU_COMPONENT_VECTOR,
                             0};
  switch (opcode) {
  case REEMOTION_VU_MACRO_IADDI:
    if (selector || destination > 15 || source > 15 || mask)
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid IADDI macro operands");
    operation.opcode = REEMOTION_VU_IADDI;
    // target carries encoded signed imm5, not a register. Narrow only after
    // validation and let the shared evaluator wrap the VI write to16 bits.
    operation.immediate =
        static_cast<std::int32_t>(target) - ((target & 16) ? 32 : 0);
    operation.target = 0;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_MFIR:
    if (selector || source > 15 || target)
      return fail(VuMacroErrorKind::unsupported, "Invalid MFIR macro operands");
    operation.opcode = REEMOTION_VU_MFIR;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_MTIR:
  case REEMOTION_VU_MACRO_RINIT:
  case REEMOTION_VU_MACRO_RXOR:
    if (selector || target || mask > 3 ||
        (opcode == REEMOTION_VU_MACRO_MTIR ? destination > 15
                                           : destination != 0))
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid scalar transfer macro operands");
    operation.opcode = opcode == REEMOTION_VU_MACRO_MTIR    ? REEMOTION_VU_MTIR
                       : opcode == REEMOTION_VU_MACRO_RINIT ? REEMOTION_VU_RINIT
                                                            : REEMOTION_VU_RXOR;
    operation.component = mask;
    operation.mask = 0;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_LQI:
  case REEMOTION_VU_MACRO_LQD:
  case REEMOTION_VU_MACRO_SQD:
  case REEMOTION_VU_MACRO_ILWR:
    if (selector || source > 15 || target ||
        (opcode == REEMOTION_VU_MACRO_ILWR && destination > 15))
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid VU memory macro operands");
    operation.opcode = opcode == REEMOTION_VU_MACRO_LQI   ? REEMOTION_VU_LQI
                       : opcode == REEMOTION_VU_MACRO_LQD ? REEMOTION_VU_LQD
                       : opcode == REEMOTION_VU_MACRO_SQD ? REEMOTION_VU_SQD
                                                          : REEMOTION_VU_ILWR;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_RGET:
  case REEMOTION_VU_MACRO_RNEXT:
    if (selector || source || target)
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid random-read macro operands");
    operation.opcode = opcode == REEMOTION_VU_MACRO_RGET ? REEMOTION_VU_RGET
                                                         : REEMOTION_VU_RNEXT;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_CLIP:
    if (selector || destination || mask != 14)
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid clipping macro operands");
    operation.opcode = REEMOTION_VU_CLIP;
    operation.component = REEMOTION_VU_COMPONENT_W;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_ABS:
  case REEMOTION_VU_MACRO_FTOI:
  case REEMOTION_VU_MACRO_ITOF:
    if (selector ||
        (opcode == REEMOTION_VU_MACRO_ABS
             ? target != 0
             : target != 0 && target != 4 && target != 12 && target != 15))
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid unary macro conversion scale or selector");
    operation.opcode = opcode == REEMOTION_VU_MACRO_ABS    ? REEMOTION_VU_ABS
                       : opcode == REEMOTION_VU_MACRO_FTOI ? REEMOTION_VU_FTOI
                                                           : REEMOTION_VU_ITOF;
    operation.immediate = static_cast<std::int32_t>(target);
    operation.target = 0;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_MOVE:
  case REEMOTION_VU_MACRO_MR32:
    if (selector || target)
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid raw transfer macro operands");
    operation.opcode = opcode == REEMOTION_VU_MACRO_MOVE ? REEMOTION_VU_MOVE
                                                         : REEMOTION_VU_MR32;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_OPMULA:
  case REEMOTION_VU_MACRO_OPMSUB:
    if (selector || mask != 14 ||
        (opcode == REEMOTION_VU_MACRO_OPMULA && destination))
      return fail(
          VuMacroErrorKind::unsupported,
          "Outer-product macros require xyz and an implicit ACC destination");
    operation.opcode = opcode == REEMOTION_VU_MACRO_OPMULA
                           ? REEMOTION_VU_OPMULA
                           : REEMOTION_VU_OPMSUB;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_NOP:
    if (selector || destination || source || target || mask)
      return fail(VuMacroErrorKind::unsupported,
                  "NOP macro requires zero operands");
    break;
  case REEMOTION_VU_MACRO_DIV:
  case REEMOTION_VU_MACRO_RSQRT:
  case REEMOTION_VU_MACRO_SQRT:
  case REEMOTION_VU_MACRO_WAITQ:
    if (selector || destination > 3 || mask > 3 ||
        (opcode == REEMOTION_VU_MACRO_SQRT && (destination || source)) ||
        (opcode == REEMOTION_VU_MACRO_WAITQ &&
         (destination || source || target || mask)))
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid Q macro component or fixed operands");
    lower = {opcode == REEMOTION_VU_MACRO_DIV     ? REEMOTION_VU_DIV
             : opcode == REEMOTION_VU_MACRO_SQRT  ? REEMOTION_VU_SQRT
             : opcode == REEMOTION_VU_MACRO_RSQRT ? REEMOTION_VU_RSQRT
                                                  : REEMOTION_VU_WAITQ,
             0,
             source,
             target,
             0,
             destination,
             static_cast<std::int32_t>(mask)};
    break;
  case REEMOTION_VU_MACRO_MADD:
  case REEMOTION_VU_MACRO_MSUB:
    operation.opcode = opcode == REEMOTION_VU_MACRO_MADD ? REEMOTION_VU_MADD
                                                         : REEMOTION_VU_MSUB;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_ADDA:
  case REEMOTION_VU_MACRO_SUBA:
  case REEMOTION_VU_MACRO_MULA:
  case REEMOTION_VU_MACRO_MADDA:
  case REEMOTION_VU_MACRO_MSUBA:
    if (destination)
      return fail(VuMacroErrorKind::unsupported,
                  "ACC macro destination must be implicit zero");
    operation.opcode = opcode == REEMOTION_VU_MACRO_ADDA   ? REEMOTION_VU_ADDA
                       : opcode == REEMOTION_VU_MACRO_SUBA ? REEMOTION_VU_SUBA
                       : opcode == REEMOTION_VU_MACRO_MULA ? REEMOTION_VU_MULA
                       : opcode == REEMOTION_VU_MACRO_MADDA
                           ? REEMOTION_VU_MADDA
                           : REEMOTION_VU_MSUBA;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_SUB:
    operation.opcode = REEMOTION_VU_SUB;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_ADD:
  case REEMOTION_VU_MACRO_MUL:
  case REEMOTION_VU_MACRO_MAX:
  case REEMOTION_VU_MACRO_MINI:
    operation.opcode = opcode == REEMOTION_VU_MACRO_ADD   ? REEMOTION_VU_ADD
                       : opcode == REEMOTION_VU_MACRO_MUL ? REEMOTION_VU_MUL
                       : opcode == REEMOTION_VU_MACRO_MAX ? REEMOTION_VU_MAX
                                                          : REEMOTION_VU_MINI;
    upper = operation;
    break;
  case REEMOTION_VU_MACRO_IADD:
  case REEMOTION_VU_MACRO_ISUB:
  case REEMOTION_VU_MACRO_IAND:
  case REEMOTION_VU_MACRO_IOR:
    if (destination > 15 || source > 15 || target > 15 || mask)
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid integer macro operands");
    operation.opcode = opcode == REEMOTION_VU_MACRO_IADD   ? REEMOTION_VU_IADD
                       : opcode == REEMOTION_VU_MACRO_ISUB ? REEMOTION_VU_ISUB
                       : opcode == REEMOTION_VU_MACRO_IAND ? REEMOTION_VU_IAND
                                                           : REEMOTION_VU_IOR;
    lower = operation;
    break;
  case REEMOTION_VU_MACRO_SQI:
  case REEMOTION_VU_MACRO_ISWR:
    if (source > 15 || target ||
        (opcode == REEMOTION_VU_MACRO_ISWR && destination > 15))
      return fail(VuMacroErrorKind::unsupported,
                  "Invalid VU macro store operands");
    operation.opcode =
        opcode == REEMOTION_VU_MACRO_SQI ? REEMOTION_VU_SQI : REEMOTION_VU_ISWR;
    lower = operation;
    break;
  default:
    return fail(VuMacroErrorKind::unsupported, "Unsupported VU macro opcode");
  }
  if (selector && !upper.opcode)
    return fail(VuMacroErrorKind::unsupported,
                "VU integer/store macros cannot broadcast");
  if (selector == 6 &&
      (opcode == REEMOTION_VU_MACRO_MAX || opcode == REEMOTION_VU_MACRO_MINI))
    return fail(VuMacroErrorKind::unsupported, "MAX/MINI have no Q form");
  platform::FloatingEnvironment fp;
  // The pure shared evaluator has no callbacks or concurrent observers. Only
  // its micro control guards require a normal PC/end tuple; restore the exact
  // device tuple on either outcome, without copying the 1056-byte state.
  const auto pc = state.micro_pc, end = state.end_pending;
  state.micro_pc = state.end_pending = 0;
  const auto rejected = vu_apply_pair(
      reinterpret_cast<std::uint8_t *>(data.data()), &state, &upper, &lower, 0);
  state.micro_pc = pc;
  state.end_pending = end;
  if (rejected)
    return fail(VuMacroErrorKind::unsupported,
                "Unsupported VU macro address or execution state");
  // Macro dependencies interlock rather than exposing micro-mode old VI
  // values. This serialized profile publishes flags before CFC2 observes them.
  // Unlike micro issue, EE's serialized producer returns with Q/D/I published.
  // WAITQ drains a preceding producer. Availability steps do not retire extra
  // EE instructions or pace the host; EE clock accounting is a separate layer.
  vu_advance(&state, vu_max_wait(3, state.q_ready));
  for (auto &row : state.vi_history)
    for (auto &value : row)
      value = 0;
  state.vi_history_count = state.vi_history_cursor = 0;
  return {};
}
} // namespace reemotion::runtime
