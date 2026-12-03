#pragma once
#include <array>
#include <cstdint>

namespace reemotion::runtime {
// Explicit external clock, independent of host pacing and absent GS registers.
// Default NTSC: 60000/1001 fields/s * 525/2 lines/field; PAL uses15625/1.
struct EeHsyncClock {
  std::uint32_t numerator = 15750000, denominator = 1001;
  // Positive frequency, at most one external edge per fp8 cost unit.
  bool valid() const noexcept;
};
// Ungated BUSCLK/H-SYNC timers. One execution owner advances absolute fp8 cost;
// device/register calls never inspect CPU state or execute guest handlers.
class EeTimers {
  struct Timer {
    std::uint32_t count{}, mode{}, compare{}, hold{};
    std::uint64_t phase{};
    // Last materialized BUSCLK cost or absolute H-SYNC edge, plus the next
    // unlatched IRQ. Ordinary device advances need only inspect the deadline.
    std::uint64_t base{}, deadline{};
  };
  std::array<Timer, 4> timers_{};
  std::uint64_t cost_{};
  std::uint64_t hsync_epoch_{};
  EeHsyncClock hsync_;
  mutable std::uint64_t hsync_edge_{};
  // A valid cache covers cost_ until the next edge. Zero next edge means that
  // no further edge is representable in uint64 cost, not an immediate event.
  mutable std::uint64_t hsync_next_{};
  mutable bool hsync_cached_{};
  std::uint64_t current_hsync_edge() const noexcept;
  bool materialize(Timer &) const noexcept;
  void refresh_deadline(Timer &) const noexcept;

public:
  explicit EeTimers(EeHsyncClock hsync = {}) : hsync_(hsync) {}
  // Start a new common raster phase at the current cost. Counts, BUSCLK
  // prescalers and pending flags survive a video-mode clock change.
  bool set_hsync(EeHsyncClock) noexcept;
  // Physical, aligned B32 registers only. Nonzero status leaves the access
  // unperformed; enabled gate modes and an invalid H-SYNC clock are
  // Unsupported.
  std::uint32_t read(std::uint64_t, std::uint32_t &out) const;
  std::uint32_t write(std::uint64_t, std::uint32_t);
  // Returns newly asserted INTC lines9..12. Caller owns pending/mask/ack.
  std::uint32_t advance(std::uint64_t absolute_cost);
  // Earliest enabled, unlatched interrupt boundary; zero means none/overflow.
  // Bit n selects timer n. Masking here only filters a scheduler query; it
  // cannot suppress counter progress or erase latched flags.
  std::uint64_t next_event(std::uint32_t timer_mask = 15) const noexcept;
};
} // namespace reemotion::runtime
