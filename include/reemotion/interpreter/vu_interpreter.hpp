#pragma once
#include "reemotion/ps2/vu_decode.hpp"
namespace reemotion::interpreter::vu {
enum class ExitReason {
  completed,
  next,
  unsupported,
  failure,
  pair_limit,
  waiting
};
struct Error {
  std::string message;
};
// micro_pc names the next pair to execute; retired counts committed pairs only.
// Unsupported/Failure preserve earlier effects but do not commit the failed
// pair.
struct Outcome {
  ExitReason reason;
  std::uint32_t micro_pc;
  std::uint64_t retired;
  std::string message;
};
struct RunOptions {
  // Zero means unlimited. A finite limit is a diagnostic, not an EE timeslice.
  std::uint64_t pair_limit{};
  // Known ordinary entries stop fallthrough blocks before their next pair.
  std::span<const std::uint32_t> leaders = {};
  ps2::VuUnit unit = ps2::VuUnit::vu0;
  const ReEmotionVuVifInputs *vif{};
  void *gif_owner{};
  // 0 committed, 5 waiting without pair effects, 3 unsupported, 4 failure.
  std::uint32_t (*xgkick)(void *, std::uint32_t qword_address){};
};
// VU0 uses 4 KiB and VU1 uses 16 KiB for each memory, selected explicitly.
// The two buffers must be disjoint from each other and state. Every call
// decodes the current instruction bytes.
[[nodiscard]] Result<Outcome, Error>
execute_block(std::span<const std::byte> micro, std::span<std::byte> data,
              ReEmotionVuStateV7 &, const RunOptions & = {});
// Repeats execute_block while it returns Next. State carries pending delay
// control across PairLimit stops; callers resume from that state without
// replay.
[[nodiscard]] Result<Outcome, Error> execute(std::span<const std::byte> micro,
                                             std::span<std::byte> data,
                                             ReEmotionVuStateV7 &,
                                             const RunOptions & = {});
} // namespace reemotion::interpreter::vu
