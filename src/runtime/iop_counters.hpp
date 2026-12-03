#pragma once
#include <array>
#include <cstdint>

namespace reemotion::runtime {
class IopCounters {
  struct Counter {
    std::uint32_t count{}, mode{}, target{}, phase{};
    bool allocated{}, fired{};
  };
  std::array<Counter, 6> counters_{};
  std::uint64_t tick_{}, observed_tick_{}, raster_epoch_{};
  // Owner-local absolute IRQ deadlines remain valid while only time passes.
  // Register observations materialize counts/flags; mutations invalidate them.
  mutable std::array<std::uint64_t, 6> deadlines_{};
  mutable bool deadlines_valid_{};
  std::uint32_t hsync_n_ = 15750000, hsync_d_ = 1001;
  std::uint32_t divisor(std::uint32_t) const;
  std::uint64_t edges(std::uint32_t, std::uint64_t) const;
  std::uint32_t materialize();
  void update_deadlines() const;

public:
  static constexpr std::array<std::uint32_t, 6> lines{4, 5, 6, 14, 15, 16};
  static bool owns(std::uint32_t);
  static std::uint32_t address(std::uint32_t index) {
    return index < 3 ? 0x1f801100 + index * 16 : 0x1f801480 + (index - 3) * 16;
  }
  void reset();
  bool set_hsync(std::uint32_t, std::uint32_t);
  std::int32_t allocate(std::uint32_t source, std::uint32_t bits,
                        std::uint32_t scale);
  std::int32_t refer(std::uint32_t source, std::uint32_t bits,
                     std::uint32_t mode, std::uint32_t mask);
  bool release(std::uint32_t id);
  bool allocated(std::uint32_t id) const;
  std::uint32_t read(std::uint32_t address, std::uint32_t width,
                     std::uint32_t &);
  std::uint32_t write(std::uint32_t address, std::uint32_t width,
                      std::uint32_t);
  std::uint32_t advance(std::uint64_t tick);
  std::uint64_t next_event(std::uint32_t line_mask) const;
};
} // namespace reemotion::runtime
