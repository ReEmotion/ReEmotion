#include "reemotion/interpreter/vu_interpreter.hpp"
#include "reemotion/platform/fp_environment.h"
#include "reemotion/ps2/vu_block.hpp"
#include "vu_semantics.h"
#include <algorithm>
namespace reemotion::interpreter::vu {
Result<Outcome, Error> execute_block(std::span<const std::byte> micro,
                                     std::span<std::byte> data,
                                     ReEmotionVuStateV7 &state,
                                     const RunOptions &options) {
  const auto capacity = ps2::vu_memory_bytes(options.unit);
  if (!capacity || micro.size() != capacity || data.size() != capacity)
    return failure(Error{"VU requires separate instruction/data memories of "
                         "the selected unit's capacity"});
  auto overlap = [](const void *a, std::size_t n, const void *b,
                    std::size_t m) {
    // Subtract ordered addresses instead of adding potentially overflowing
    // endpoints. Data writes must not corrupt instruction bytes or state.
    const auto x = reinterpret_cast<std::uintptr_t>(a),
               y = reinterpret_cast<std::uintptr_t>(b);
    return x <= y ? y - x < n : x - y < m;
  };
  if (overlap(micro.data(), capacity, data.data(), capacity) ||
      overlap(&state, sizeof(state), data.data(), capacity) ||
      overlap(&state, sizeof(state), micro.data(), capacity))
    return failure(
        Error{"VU state, instruction memory and data memory must be disjoint"});
  // Scope the selected profile to the call, including early returns. Caller
  // rounding, exception flags and denormal controls are restored together.
  platform::FloatingEnvironment environment;
  std::uint64_t retired = 0;
  auto outcome = [&](ExitReason reason, std::string message = {}) {
    return Outcome{reason, state.micro_pc, retired, std::move(message)};
  };
  if (!vu_state_valid_unit(&state, static_cast<std::uint32_t>(options.unit)))
    return outcome(ExitReason::failure, "Invalid VU execution state");
  if (state.end_pending == 2)
    // A completed state does not restart the program; an explicit VU start
    // resets execution controls before this API is called again.
    return outcome(ExitReason::completed);
  for (;;) {
    // Stop before decoding/committing the next pair; pending delay state
    // remains intact, so a later call can finish the slot with its original
    // captured target.
    if (options.pair_limit && retired == options.pair_limit)
      return outcome(ExitReason::pair_limit);
    if (state.micro_pc > capacity - 8)
      return outcome(
          ExitReason::unsupported,
          "VU instruction wrap or missing termination is unsupported");
    auto pair =
        ps2::decode_vu_pair(micro.subspan(state.micro_pc, 8), state.micro_pc);
    if (!pair)
      return outcome(pair.error().kind ==
                             ps2::VuDecodeErrorKind::reserved_encoding
                         ? ExitReason::failure
                         : ExitReason::unsupported,
                     pair.error().message);
    if (pair->controls & ~24u)
      return outcome(ExitReason::unsupported,
                     "VU M/D/T control is unsupported");
    bool finishes_branch = state.branch_pending;
    // Remember pending control before commit: the evaluator clears it while
    // applying the slot. Yield at its chosen successor even if that PC was not
    // present in a static leader list.
    // The shared C semantic core validates the entire pair before any state or
    // DataMem write. Native lowering uses the same core and commit contract.
    if (pair->lower.opcode == REEMOTION_VU_XGKICK) {
      if (options.unit != ps2::VuUnit::vu1 || !options.xgkick ||
          state.end_pending)
        return outcome(
            ExitReason::unsupported,
            "XGKICK requires a VU1 GIF capability outside an E delay slot");
      auto next = state;
      ReEmotionVuOperationV1 nop{};
      nop.component = REEMOTION_VU_COMPONENT_VECTOR;
      if (vu_validate_pair(&next, &pair->upper, &nop, pair->end(), 1,
                           options.vif))
        return outcome(ExitReason::unsupported,
                       "Unsupported XGKICK pair controls");
      vu_advance(&next, vu_wait_vi(&next, pair->lower.source));
      if (vu_apply_pair_unit(reinterpret_cast<std::uint8_t *>(data.data()),
                             &next, &pair->upper, &nop, pair->end(), 1,
                             options.vif))
        return outcome(ExitReason::unsupported, "Invalid XGKICK pair");
      const auto status = options.xgkick(options.gif_owner,
                                         state.vi[pair->lower.source] & 0x3ff);
      if (status == 5)
        return outcome(ExitReason::waiting);
      if (status)
        return outcome(status == 3 ? ExitReason::unsupported
                                   : ExitReason::failure,
                       "XGKICK transfer failed");
      state = next;
    } else if (vu_apply_pair_unit(
                   reinterpret_cast<std::uint8_t *>(data.data()), &state,
                   &pair->upper, &pair->lower, pair->end(),
                   static_cast<std::uint32_t>(options.unit), options.vif))
      return outcome(ExitReason::unsupported,
                     "VU pair requires unsupported control or delay-slot "
                     "semantics");
    ++retired;
    if (state.end_pending == 2)
      return outcome(ExitReason::completed);
    if (finishes_branch ||
        (!state.branch_pending && !state.end_pending &&
         std::find(options.leaders.begin(), options.leaders.end(),
                   state.micro_pc) != options.leaders.end()))
      return outcome(ExitReason::next);
  }
}
Result<Outcome, Error> execute(std::span<const std::byte> micro,
                               std::span<std::byte> data,
                               ReEmotionVuStateV7 &state,
                               const RunOptions &options) {
  std::uint64_t retired = 0;
  for (;;) {
    // Budgets cover the whole run, not each block. Never pass a depleted budget
    // as zero, because zero deliberately means unlimited to execute_block.
    auto part = execute_block(
        micro, data, state,
        {options.pair_limit ? options.pair_limit - retired : 0, options.leaders,
         options.unit, options.vif, options.gif_owner, options.xgkick});
    if (!part)
      return failure(part.error());
    retired += part->retired;
    part->retired = retired;
    if (part->reason != ExitReason::next)
      return part;
    if (options.pair_limit && retired >= options.pair_limit) {
      part->reason = ExitReason::pair_limit;
      return part;
    }
  }
}
} // namespace reemotion::interpreter::vu
