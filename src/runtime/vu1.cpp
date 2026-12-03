#include "reemotion/runtime/vu1.hpp"
#include <algorithm>
namespace reemotion::runtime {
namespace {
bool access(std::uint32_t address, std::uint32_t width) {
  return (width == 1 || width == 2 || width == 4 || width == 8 ||
          width == 16) &&
         !(address & (width - 1)) && address >= 0x11008000 &&
         address < 0x11010000 && width <= 0x4000 - (address & 0x3fff);
}
} // namespace
std::uint32_t Vu1::read(std::uint32_t address, std::uint32_t width,
                        unsigned __int128 &out) const {
  if (!access(address, width))
    return REEMOTION_RUNTIME_UNSUPPORTED;
  if (busy_)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  const auto &memory = address < 0x1100c000 ? micro_ : data_;
  unsigned __int128 bits{};
  for (std::uint32_t i = 0; i < width; ++i)
    bits |= static_cast<unsigned __int128>(memory[(address & 0x3fff) + i])
            << (i * 8);
  out = bits;
  return 0;
}
std::uint32_t Vu1::write(std::uint32_t address, std::uint32_t width,
                         std::uint64_t lo, std::uint64_t hi) {
  if (!access(address, width))
    return REEMOTION_RUNTIME_UNSUPPORTED;
  if (busy_)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  auto &memory = address < 0x1100c000 ? micro_ : data_;
  for (std::uint32_t i = 0; i < width; ++i)
    memory[(address & 0x3fff) + i] =
        static_cast<std::uint8_t>(i < 8 ? lo >> (i * 8) : hi >> ((i - 8) * 8));
  return 0;
}
std::uint32_t Vu1::start(std::uint32_t pc, bool resume,
                         const ReEmotionVuVifInputs &vif, std::uint64_t limit,
                         std::span<const VuNativeBlock> blocks) {
  (void)blocks; // Runtime-uploaded VU1 always interprets.
  auto status = begin(pc, resume, vif, limit);
  while (!status && busy_)
    status = step();
  return status;
}
std::uint32_t Vu1::begin(std::uint32_t pc, bool resume,
                         const ReEmotionVuVifInputs &vif, std::uint64_t limit) {
  if (busy_ || failed_)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  const auto entry = resume ? state_.micro_pc : pc;
  if ((entry & 7) || entry > REEMOTION_VU1_MEMORY_BYTES - 8)
    return REEMOTION_RUNTIME_UNSUPPORTED;
  before_ = state_;
  error_.clear();
  inputs_ = vif;
  run_retired_ = 0;
  limit_ = limit;
  state_.micro_pc = entry;
  state_.end_pending = state_.branch_pending = state_.branch_pc =
      state_.branch_target = 0;
  busy_ = true;
  return 0;
}
std::uint32_t Vu1::step(std::uint32_t pairs) {
  if (!busy_ || !pairs || pairs > 256)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  const auto remaining =
      limit_ ? std::min<std::uint64_t>(pairs, limit_ - run_retired_) : pairs;
  auto outcome = execute_vu1(
      std::as_bytes(std::span(micro_)),
      std::as_writable_bytes(std::span(data_)), state_, {},
      {remaining, {}, ps2::VuUnit::vu1, &inputs_, gif_owner_, xgkick_});
  if (!outcome) {
    error_ = outcome.error().message;
    busy_ = false;
    failed_ = true;
    return REEMOTION_RUNTIME_HOST_FAILURE;
  }
  native_blocks_ += outcome->native_blocks;
  interpreted_blocks_ += outcome->interpreted_blocks;
  retired_ += outcome->execution.retired;
  run_retired_ += outcome->execution.retired;
  if (outcome->execution.reason == interpreter::vu::ExitReason::waiting)
    return 0;
  if (outcome->execution.reason == interpreter::vu::ExitReason::completed) {
    busy_ = false;
    ++starts_;
    return 0;
  }
  if (outcome->execution.reason == interpreter::vu::ExitReason::pair_limit &&
      (!limit_ || run_retired_ < limit_))
    return 0;
  busy_ = false;
  error_ = outcome->execution.reason == interpreter::vu::ExitReason::pair_limit
               ? "VU1 diagnostic pair limit exhausted"
               : outcome->execution.message;
  if (!run_retired_ &&
      outcome->execution.reason == interpreter::vu::ExitReason::unsupported) {
    state_ = before_;
    return REEMOTION_RUNTIME_UNSUPPORTED;
  }
  // Earlier stores and pipeline updates survive terminal failure. Re-entering
  // the EE command would replay its committed VU work, so latch the failure.
  failed_ = true;
  return REEMOTION_RUNTIME_HOST_FAILURE;
}
void Vu1::reset() noexcept {
  const auto previous = state_;
  state_ = {};
  for (std::uint32_t i = 0; i < 32; ++i)
    std::copy(std::begin(previous.vf[i]), std::end(previous.vf[i]),
              state_.vf[i]);
  std::copy(std::begin(previous.acc), std::end(previous.acc), state_.acc);
  std::copy(std::begin(previous.vi), std::end(previous.vi), state_.vi);
  state_.scalar_i = previous.scalar_i;
  state_.scalar_q = previous.scalar_q;
  state_.scalar_r = previous.scalar_r;
  std::fill(std::begin(state_.vf[0]), std::end(state_.vf[0]), 0);
  state_.vf[0][3] = 0x3f800000;
  state_.vi[0] = 0;
  busy_ = failed_ = false;
  error_.clear();
  run_retired_ = limit_ = 0;
}
} // namespace reemotion::runtime
