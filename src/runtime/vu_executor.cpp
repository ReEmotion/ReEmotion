#include "reemotion/runtime/vu_executor.hpp"
#include "reemotion/platform/fp_environment.h"
#include "reemotion/ps2/vu_block.hpp"
#include "reemotion/support/logger.hpp"
#include "vu_semantics.h"
#include <algorithm>
#include <array>
#include <bitset>
namespace reemotion::runtime {
// This selector owns no code cache. Package entries remain borrowed and every
// selection consults current MicroMem, allowing uploads to change while the
// same immutable native catalogue remains loaded.
const VuNativeBlock *find_vu_block(std::span<const VuNativeBlock> blocks,
                                   std::span<const std::byte> micro,
                                   std::uint32_t pc, std::uint32_t profile,
                                   ps2::VuUnit unit) {
  const auto capacity = ps2::vu_memory_bytes(unit);
  if (!capacity || micro.size() != capacity || pc > capacity - 8 || (pc & 7))
    return nullptr;
  // A pair-aligned source length is a bounded direct index. This avoids
  // rescanning a length list for every content version and shares CRC work
  // without treating a collision as identity.
  std::array<std::uint32_t, REEMOTION_VU1_MEMORY_BYTES / 8> hashes;
  std::bitset<REEMOTION_VU1_MEMORY_BYTES / 8> hashed;
  for (const auto &block : blocks) {
    if (block.unit != unit || block.micro_pc != pc ||
        block.numeric_profile != profile ||
        (unit == ps2::VuUnit::vu0 ? !block.entry : !block.vu1_entry) ||
        block.source.empty() || block.source.size() % 8 ||
        block.source.size() > capacity - pc)
      continue;
    auto bytes = micro.subspan(pc, block.source.size());
    const auto index = bytes.size() / 8 - 1;
    if (!hashed[index]) {
      hashes[index] = ps2::vu_crc32c(bytes);
      hashed[index] = true;
    }
    if (hashes[index] == block.crc32c &&
        std::equal(bytes.begin(), bytes.end(), block.source.begin())) {
      support::log(support::LogLevel::trace, "vu",
                   "Native block matched; micro_pc={:#x} bytes={} crc32c={:#x}",
                   pc, bytes.size(), hashes[index]);
      return &block;
    }
    support::log(support::LogLevel::trace, "vu",
                 "Native candidate byte mismatch; micro_pc={:#x} bytes={}", pc,
                 bytes.size());
  }
  return nullptr;
}
Result<VuExecutionOutcome, interpreter::vu::Error> static execute_vu_domain(
    std::span<const std::byte> micro, std::span<std::byte> data,
    ReEmotionVuStateV7 &state, std::span<const VuNativeBlock> blocks,
    const interpreter::vu::RunOptions &options) {
  using namespace interpreter::vu;
  const auto capacity = ps2::vu_memory_bytes(options.unit);
  if (!capacity || micro.size() != capacity || data.size() != capacity)
    return failure(interpreter::vu::Error{
        "VU memories must match the selected processor capacity"});
  auto overlap = [](const void *a, std::size_t n, const void *b,
                    std::size_t m) {
    auto x = reinterpret_cast<std::uintptr_t>(a),
         y = reinterpret_cast<std::uintptr_t>(b);
    return x <= y ? y - x < n : x - y < m;
  };
  if (overlap(micro.data(), capacity, data.data(), capacity) ||
      overlap(&state, sizeof(state), micro.data(), capacity) ||
      overlap(&state, sizeof(state), data.data(), capacity))
    return failure(
        interpreter::vu::Error{"VU buffers and state must be disjoint"});
  // Native and interpreted blocks use the same experimental FP environment.
  // Restore the caller's controls and status on every return, including errors.
  platform::FloatingEnvironment fp;
  VuExecutionOutcome result{};
  auto finish = [&](ExitReason reason, std::string message = {}) {
    result.execution.reason = reason;
    result.execution.micro_pc = state.micro_pc;
    result.execution.message = std::move(message);
    return result;
  };
  std::vector<std::uint32_t> leaders(options.leaders.begin(),
                                     options.leaders.end());
  // Stop interpreted fallthrough at packaged entries to try native code again.
  for (const auto &b : blocks)
    if (b.unit == options.unit)
      leaders.push_back(b.micro_pc);
  std::sort(leaders.begin(), leaders.end());
  leaders.erase(std::unique(leaders.begin(), leaders.end()), leaders.end());
  for (;;) {
    if (!vu_state_valid_unit(&state, static_cast<std::uint32_t>(options.unit)))
      return finish(ExitReason::failure, "Invalid VU v7 execution state");
    if (state.end_pending == 2)
      return finish(ExitReason::completed);
    if (options.pair_limit && result.execution.retired >= options.pair_limit)
      return finish(ExitReason::pair_limit);
    auto remaining =
        options.pair_limit ? options.pair_limit - result.execution.retired : 0;
    // A budget stop may leave a captured branch/E slot. Interpret that slot
    // before using a normal native entry, which requires no pending delay
    // state.
    const auto *native =
        (!state.end_pending && !state.branch_pending)
            ? find_vu_block(blocks, micro, state.micro_pc, 1, options.unit)
            : nullptr;
    if (native) {
      // Count actual invocations, including rejected candidates, separately
      // from committed pairs. Execution accounting must not infer retirement
      // from selecting a native pointer or successfully matching a hash.
      ReEmotionVuReplyV1 reply{};
      auto status = options.unit == ps2::VuUnit::vu0
                        ? native->entry(micro.data(), data.data(), &state,
                                        remaining, &reply)
                        : native->vu1_entry(micro.data(), data.data(), &state,
                                            remaining, &reply, options.vif);
      ++result.native_blocks;
      result.execution.retired += reply.retired;
      // Replies describe the current committed state. An invalid reply is
      // fatal; retrying the entry could duplicate a store or already executed
      // slot.
      if (reply.reserved || reply.stop_pc != state.micro_pc ||
          reply.retired > native->source.size() / 8 ||
          (remaining && reply.retired > remaining) || status > 5 ||
          ((status == 1) && reply.retired))
        return finish(ExitReason::failure, "Invalid native VU block reply");
      if (status == 0) {
        if (state.end_pending != 2)
          return finish(ExitReason::failure,
                        "Native VU completion lacks E retirement");
        return finish(ExitReason::completed);
      }
      if (status == 3) {
        // Next without retirement could spin forever between selectors. Treat
        // that broken native contract as Failure rather than trying it again.
        if (!reply.retired)
          return finish(ExitReason::failure, "Native VU Next made no progress");
        continue;
      }
      if (status == 4)
        return finish(ExitReason::pair_limit);
      if (status == 5)
        return finish(ExitReason::failure, "Native VU block failure");
      // Mismatch/unsupported continues only from the current, unretired pair.
      support::log(support::LogLevel::trace, "vu",
                   "Native block falling back; status={} micro_pc={:#x}",
                   status, state.micro_pc);
      if (options.pair_limit && result.execution.retired >= options.pair_limit)
        return finish(ExitReason::pair_limit);
      remaining = options.pair_limit
                      ? options.pair_limit - result.execution.retired
                      : 0;
    }
    support::log(
        support::LogLevel::trace, "vu",
        "Interpreting block; micro_pc={:#x} pending_branch={} pending_end={}",
        state.micro_pc, state.branch_pending, state.end_pending);
    auto interpreted =
        execute_block(micro, data, state,
                      {remaining, leaders, options.unit, options.vif,
                       options.gif_owner, options.xgkick});
    // Interpretation uses the current byte stream, not predecoded candidate
    // records. Its Next outcome returns to this selector with all state intact.
    if (!interpreted)
      return failure(interpreted.error());
    ++result.interpreted_blocks;
    result.execution.retired += interpreted->retired;
    if (interpreted->reason != ExitReason::next)
      return finish(interpreted->reason, interpreted->message);
  }
}
Result<VuExecutionOutcome, interpreter::vu::Error>
execute_vu0(std::span<const std::byte> micro, std::span<std::byte> data,
            ReEmotionVuStateV7 &state, std::span<const VuNativeBlock> blocks,
            const interpreter::vu::RunOptions &options) {
  if (options.unit != ps2::VuUnit::vu0)
    return failure(interpreter::vu::Error{"VU0 selector requires VU0 domain"});
  return execute_vu_domain(micro, data, state, blocks, options);
}
Result<VuExecutionOutcome, interpreter::vu::Error>
execute_vu1(std::span<const std::byte> micro, std::span<std::byte> data,
            ReEmotionVuStateV7 &state, std::span<const VuNativeBlock>,
            const interpreter::vu::RunOptions &options) {
  if (options.unit != ps2::VuUnit::vu1)
    return failure(interpreter::vu::Error{"VU1 selector requires VU1 domain"});
  // VU1 programs are supplied and replaced at runtime. Always interpret the
  // actual uploaded MicroMem, including when an older package has candidates.
  return execute_vu_domain(micro, data, state, {}, options);
}
} // namespace reemotion::runtime
