#pragma once
#include "reemotion/runtime/vu0_abi.h"
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace reemotion::runtime {
enum class VuMacroErrorKind { invalid_memory, invalid_state, unsupported };
struct VuMacroError {
  VuMacroErrorKind kind;
  std::string message;
};
// Borrows disjoint DataMem/state for this call. The owner must serialize macro
// operations, micro execution and uploads. Requires stopped control/flags;
// publishes results/flags but preserves TPC and completion controls. Failure
// leaves both buffers unchanged. Uses the selected experimental VU profile.
// ACC writers require destination0 and preserve unselected ACC lanes; MADD/MSUB
// read ACC without modifying it. See doc/vu-execution.md for operand contracts.
// Upper kinds accept ft broadcasts in opcode bits10:8 (x/y/z/w=1..4); inputs
// are captured before overlapping writes. Zero selects ordinary vector input;
// 5/6 select shared I/published Q with target0 and require no pending Q.
// DIV/SQRT/RSQRT/WAITQ accept legal pending Q, interlock and publish completed
// Q/D/I before return. They use scalar components as specified in vu0_abi.h.
// Unary/transfer kinds preserve flags; conversion scale is passed in target.
// Outer products fix mask14 and preserve w; NOP has zero operands. Both use
// the same pre-effect checks, ownership and completion boundaries.
// Updating memory macros retain16-bit VI addressing and reject unavailable
// windows before any write/update. Raw VI/VF transfers do no FP conversion;
// random state is deterministic and clipping changes only its flag history.
[[nodiscard]] Result<void, VuMacroError>
execute_vu0_macro(std::span<std::byte> data, ReEmotionVuStateV7 &state,
                  std::uint32_t opcode, std::uint32_t destination,
                  std::uint32_t source, std::uint32_t target,
                  std::uint32_t mask);
} // namespace reemotion::runtime
