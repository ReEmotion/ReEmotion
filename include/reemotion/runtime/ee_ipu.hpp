#pragma once
#include "reemotion/support/profiling.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace reemotion::runtime {
// EE-owned IPU, advanced at device observation boundaries. No guest memory
// span or host worker owns this state.
class EeIpu {
  friend struct EeIpuTestAccess;
  profiling::RuntimeCounters profile_;
  std::array<std::uint8_t, 128> fifo_{}, output_{};
  std::array<std::array<std::uint8_t, 64>, 2> matrices_{};
  std::array<std::uint16_t, 16> clut_{};
  std::array<std::uint16_t, 2> thresholds_{};
  std::array<std::int16_t, 3> dc_{};
  std::array<std::array<std::int16_t, 64>, 6> blocks_{};
  std::array<std::uint8_t, 1024> raw_{}, pending_{};
  std::uint32_t control_{}, begin_{}, size_{}, bit_{}, command_{}, index_{},
      data_{};
  unsigned out_begin_{}, out_size_{}, pending_size_{}, pending_at_{};
  unsigned phase_{}, block_{}, coefficient_{}, dc_size_{}, qsc_{}, pattern_{},
      dt_{}, mb_type_{}, mb_count_{};
  bool busy_{}, irq_{}, intra_{}, reset_dc_{};
  unsigned available() const noexcept {
    return size_ * 8 > bit_ ? size_ * 8 - bit_ : 0;
  }
  std::uint32_t peek(unsigned count, unsigned offset = 0) const;
  bool get(unsigned count, std::uint32_t &value);
  void consume(unsigned count);
  int symbol(unsigned table, std::uint32_t &, unsigned &bits,
             bool advance = true);
  int run_level(unsigned &run, int &level);
  void finish(std::uint32_t flags = 0);
  bool flush();
  void start_blocks();
  bool decode_blocks();
  void transform(unsigned);
  void arrange();
  void convert(bool pack);

public:
  enum class Progress { idle, input, output, runnable };

private:
  Progress progress_ = Progress::idle;
  std::uint64_t macroblocks_{};
  Progress step_impl();

public:
  EeIpu();
  profiling::RuntimeStatistics take_statistics() { return profile_.take(); }
  std::uint32_t read(std::uint64_t, std::uint32_t, unsigned __int128 &) const;
  std::uint32_t write(std::uint64_t, std::uint32_t, std::uint64_t,
                      std::uint64_t = 0);
  unsigned input(std::span<const std::byte>);
  unsigned output(std::span<std::byte>);
  Progress step(); // At most one macroblock; never calls host/guest code.
  Progress progress() const noexcept { return progress_; }
  std::uint64_t macroblocks() const noexcept { return macroblocks_; }
  bool busy() const noexcept { return busy_; }
  unsigned input_space() const noexcept { return (128 - size_) & ~15u; }
  unsigned output_size() const noexcept { return out_size_; }
  bool take_interrupt() noexcept {
    const bool v = irq_;
    irq_ = false;
    return v;
  }
};
} // namespace reemotion::runtime
