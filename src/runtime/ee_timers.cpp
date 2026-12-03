#include "reemotion/runtime/ee_timers.hpp"
#include <algorithm>

namespace reemotion::runtime {
namespace {
constexpr std::uint32_t count_enable = 0x80, zero_return = 0x40;
constexpr std::uint32_t compare_enable = 0x100, overflow_enable = 0x200;
constexpr std::uint32_t compare_flag = 0x400, overflow_flag = 0x800;
// One BUSCLK tick is two EE ticks, each represented by eight cost units.
constexpr std::array<std::uint64_t, 3> periods{16, 256, 4096};
constexpr std::uint64_t cost_hz = 294912000ULL * 8;
unsigned __int128 hsync_edges(std::uint64_t cost, EeHsyncClock clock) {
  return static_cast<unsigned __int128>(cost) * clock.numerator /
         (cost_hz * clock.denominator);
}
bool reg(std::uint64_t a, unsigned &timer, unsigned &offset) {
  if (a < 0x10000000 || a >= 0x10002000)
    return false;
  timer = unsigned((a - 0x10000000) / 0x800);
  offset = unsigned(a & 0x7ff);
  return offset == 0 || offset == 0x10 || offset == 0x20 ||
         (offset == 0x30 && timer < 2);
}
std::uint64_t target_distance(std::uint32_t count, std::uint32_t target) {
  const auto distance = (target + 65536u - count) & 0xffff;
  return distance ? distance : 65536u;
}
} // namespace
bool EeHsyncClock::valid() const noexcept {
  return numerator && denominator && numerator <= cost_hz * denominator;
}
bool EeTimers::set_hsync(EeHsyncClock clock) noexcept {
  if (!clock.valid())
    return false;
  if (clock.numerator != hsync_.numerator ||
      clock.denominator != hsync_.denominator) {
    // Settle external counters under the old raster before starting the new
    // common phase. Internal prescalers are independent of this clock change.
    for (auto &timer : timers_)
      if ((timer.mode & 3) == 3)
        materialize(timer);
    hsync_ = clock;
    hsync_epoch_ = cost_;
    hsync_cached_ = false;
    for (auto &timer : timers_)
      if ((timer.mode & 3) == 3) {
        timer.base = 0;
        refresh_deadline(timer);
      }
  }
  return true;
}
std::uint32_t EeTimers::read(std::uint64_t a, std::uint32_t &out) const {
  unsigned index, offset;
  if (!reg(a, index, offset))
    return 3;
  auto t = timers_[index];
  if (offset == 0)
    materialize(t); // COUNT reads do not change the owner's IRQ/deadline state.
  out = offset == 0      ? t.count
        : offset == 0x10 ? t.mode
        : offset == 0x20 ? t.compare
                         : t.hold;
  return 0;
}
std::uint32_t EeTimers::write(std::uint64_t a, std::uint32_t value) {
  unsigned index, offset;
  if (!reg(a, index, offset))
    return 3;
  auto &t = timers_[index];
  if (offset == 0x10) {
    if ((value & ~0xfffu) || (value & 4) ||
        ((value & 3) == 3 && !hsync_.valid()))
      return 3;
    materialize(t);
    if ((value & 3) != (t.mode & 3)) {
      t.phase = 0;
      t.base = (value & 3) == 3 ? current_hsync_edge() : cost_;
    }
    // Status is sticky and write-one-to-clear; writing zero preserves it.
    t.mode = (t.mode & 0xc00 & ~value) | (value & 0x3ff);
  } else if (offset == 0) {
    materialize(t);
    t.count = value & 0xffff;
    t.phase = 0;
  } else if (offset == 0x20) {
    materialize(t);
    t.compare = value & 0xffff;
  } else {
    t.hold = value & 0xffff;
    return 0; // HOLD neither materializes COUNT nor changes its deadline.
  }
  refresh_deadline(t);
  return 0;
}
std::uint32_t EeTimers::advance(std::uint64_t cost) {
  if (cost < cost_)
    return 0; // The outer device owner rejects backwards time.
  cost_ = cost;
  std::uint32_t pending = 0;
  for (unsigned i = 0; i < timers_.size(); ++i) {
    auto &t = timers_[i];
    if (!t.deadline || cost < t.deadline)
      continue;
    if (materialize(t))
      pending |= 1u << (9 + i);
    refresh_deadline(t);
  }
  return pending;
}
std::uint64_t EeTimers::current_hsync_edge() const noexcept {
  if (!hsync_cached_ || (hsync_next_ && cost_ >= hsync_next_)) {
    hsync_edge_ = std::uint64_t(hsync_edges(cost_ - hsync_epoch_, hsync_));
    const auto scaled = (static_cast<unsigned __int128>(hsync_edge_) + 1) *
                        cost_hz * hsync_.denominator;
    const auto next = (scaled + hsync_.numerator - 1) / hsync_.numerator;
    hsync_next_ = next <= UINT64_MAX - hsync_epoch_
                      ? hsync_epoch_ + std::uint64_t(next)
                      : 0;
    hsync_cached_ = true;
  }
  return hsync_edge_;
}
bool EeTimers::materialize(Timer &t) const noexcept {
  const auto now = (t.mode & 3) == 3 ? current_hsync_edge() : cost_;
  const auto elapsed = now - t.base;
  t.base = now;
  if (!(t.mode & count_enable))
    return false;
  auto ticks = elapsed;
  if ((t.mode & 3) != 3) {
    const auto shift = 4 + 4 * (t.mode & 3);
    const auto period = UINT64_C(1) << shift;
    // Divide before adding phase so UINT64_MAX elapsed costs cannot overflow.
    const auto tail = (elapsed & (period - 1)) + t.phase;
    ticks = (elapsed >> shift) + (tail >> shift);
    t.phase = tail & (period - 1);
  }
  if (!ticks)
    return false;
  const auto compare = target_distance(t.count, t.compare);
  const auto overflow = 65536u - t.count;
  bool equal = ticks >= compare;
  bool wrapped = ticks >= overflow;
  if ((t.mode & zero_return) && equal) {
    // Compare-zero denotes the wrap boundary. Multiple resets are folded,
    // retaining both the final counter and whether an overflow preceded it.
    const auto cycle = t.compare ? t.compare : 65536u;
    wrapped = (compare >= overflow) || (!t.compare && ticks >= compare);
    t.count = std::uint32_t((ticks - compare) % cycle);
  } else {
    t.count = std::uint32_t((t.count + ticks) & 0xffff);
  }
  // Per hardware/PCSX2, flags latch on an enabled interrupt. INTC ack alone
  // does not rearm it; software must clear the corresponding MODE flag.
  const auto flags =
      (equal && (t.mode & compare_enable) ? compare_flag : 0u) |
      (wrapped && (t.mode & overflow_enable) ? overflow_flag : 0u);
  const bool asserted = flags & ~t.mode;
  t.mode |= flags;
  return asserted;
}
void EeTimers::refresh_deadline(Timer &t) const noexcept {
  t.deadline = 0;
  if (!(t.mode & count_enable))
    return;
  std::uint64_t ticks = UINT64_MAX;
  if ((t.mode & compare_enable) && !(t.mode & compare_flag))
    ticks = target_distance(t.count, t.compare);
  if ((t.mode & overflow_enable) && !(t.mode & overflow_flag)) {
    // A zero-return compare below the wrap prevents overflow, unless the
    // count was explicitly placed past that compare.
    if (!(t.mode & zero_return) || !t.compare || t.count >= t.compare)
      ticks = std::min(ticks, std::uint64_t(65536u - t.count));
  }
  if (ticks == UINT64_MAX)
    return;
  if ((t.mode & 3) == 3) {
    // Invert the absolute edge index with ceil division; rounding each
    // horizontal period separately would drift and break idle wake deadlines.
    const auto edge = static_cast<unsigned __int128>(t.base) + ticks;
    const auto scaled = edge * cost_hz * hsync_.denominator;
    const auto boundary =
        hsync_epoch_ + (scaled + hsync_.numerator - 1) / hsync_.numerator;
    if (boundary <= UINT64_MAX) {
      t.deadline = std::uint64_t(boundary);
    }
    return;
  }
  const auto delta = ticks * periods[t.mode & 3] - t.phase;
  if (delta <= UINT64_MAX - cost_) {
    t.deadline = cost_ + delta;
  }
}
std::uint64_t EeTimers::next_event(std::uint32_t timer_mask) const noexcept {
  std::uint64_t result = 0;
  for (unsigned i = 0; i < timers_.size(); ++i) {
    const auto next = timers_[i].deadline;
    if ((timer_mask & (1u << i)) && next)
      result = result ? std::min(result, next) : next;
  }
  return result;
}
} // namespace reemotion::runtime
