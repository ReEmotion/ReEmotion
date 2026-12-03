#pragma once
#include "reemotion/runtime/vu_executor.hpp"
#include <array>

namespace reemotion::runtime {
// Single-owner VU1 core. Runtime owns it on the VIF1/VU1 worker; begin/step
// retain state across bounded slices. start remains a synchronous core/test
// convenience, never a Runtime fallback. Current uploaded bytes always
// interpret.
class Vu1 {
  std::array<std::uint8_t, REEMOTION_VU1_MEMORY_BYTES> micro_{}, data_{};
  ReEmotionVuStateV7 state_{};
  ReEmotionVuStateV7 before_{};
  ReEmotionVuVifInputs inputs_{};
  std::uint64_t starts_{}, retired_{}, native_blocks_{}, interpreted_blocks_{};
  std::uint64_t run_retired_{}, limit_{};
  bool busy_{}, failed_{};
  std::string error_;
  void *gif_owner_{};
  std::uint32_t (*xgkick_)(void *, std::uint32_t){};

public:
  Vu1() { state_.vf[0][3] = 0x3f800000; }
  void bind_gif(void *owner, std::uint32_t (*kick)(void *, std::uint32_t)) {
    gif_owner_ = owner;
    xgkick_ = kick;
  }
  std::span<std::uint8_t> micro() { return micro_; }
  std::span<std::uint8_t> data() { return data_; }
  const ReEmotionVuStateV7 &state() const { return state_; }
  std::uint64_t starts() const { return starts_; }
  std::uint64_t retired() const { return retired_; }
  std::uint64_t native_blocks() const { return native_blocks_; }
  std::uint64_t interpreted_blocks() const { return interpreted_blocks_; }
  bool busy() const { return busy_; }
  const std::string &error() const { return error_; }
  std::uint32_t begin(std::uint32_t pc, bool resume,
                      const ReEmotionVuVifInputs &, std::uint64_t limit = 0);
  // Owner-only bounded execution. Zero status can mean still busy; a slice is
  // not a diagnostic PairLimit failure or another invocation.
  std::uint32_t step(std::uint32_t pairs = 256);
  void halt() noexcept { busy_ = false; }
  void reset() noexcept;
  std::uint32_t start(std::uint32_t pc, bool resume,
                      const ReEmotionVuVifInputs &,
                      std::uint64_t pair_limit = 0,
                      std::span<const VuNativeBlock> blocks = {});
  // Checked physical EE windows. Each access remains within one memory bank;
  // no guest address is ever converted into a host pointer.
  std::uint32_t read(std::uint32_t address, std::uint32_t width,
                     unsigned __int128 &out) const;
  std::uint32_t write(std::uint32_t address, std::uint32_t width,
                      std::uint64_t lo, std::uint64_t hi);
};
} // namespace reemotion::runtime
