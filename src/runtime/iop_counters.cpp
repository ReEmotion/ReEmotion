#include "iop_counters.hpp"
#include "reemotion/runtime/abi_constants.h"
#include <algorithm>
#include <optional>

namespace reemotion::runtime {
namespace {
constexpr std::uint64_t clock_hz = 36864000;
constexpr std::array<std::uint32_t, 6> sources{3, 5, 1, 5, 1, 1};
constexpr std::array<std::uint32_t, 6> scales{1, 1, 8, 1, 256, 256};
std::optional<std::uint32_t> index(std::uint32_t address) {
  for (std::uint32_t i = 0; i < 6; ++i)
    if (address >= IopCounters::address(i) &&
        address < IopCounters::address(i) + 12 && !(address & 3))
      return i;
  return {};
}
std::uint64_t modulus(std::uint32_t i) {
  return i < 3 ? 0x10000 : 0x100000000ULL;
}
std::uint64_t distance(std::uint32_t count, std::uint32_t target,
                       std::uint32_t i) {
  return target > count ? target - count : modulus(i) - count + target;
}
} // namespace
bool IopCounters::owns(std::uint32_t at) { return index(at).has_value(); }
void IopCounters::reset() {
  counters_ = {};
  tick_ = observed_tick_ = raster_epoch_ = 0;
  deadlines_valid_ = false;
  hsync_n_ = 15750000;
  hsync_d_ = 1001;
}
bool IopCounters::set_hsync(std::uint32_t n, std::uint32_t d) {
  if (!n || !d || n > clock_hz * d)
    return false;
  if (hsync_n_ != n || hsync_d_ != d) {
    materialize();
    hsync_n_ = n;
    hsync_d_ = d;
    raster_epoch_ = tick_;
    deadlines_valid_ = false;
  }
  return true;
}
bool IopCounters::allocated(std::uint32_t id) const {
  return id && id <= 6 && counters_[id - 1].allocated;
}
std::int32_t IopCounters::allocate(std::uint32_t source, std::uint32_t bits,
                                   std::uint32_t scale) {
  if ((source != 1 && source != 2 && source != 4) ||
      (bits != 16 && bits != 32) ||
      (scale != 1 && scale != 8 && scale != 16 && scale != 256))
    return -1;
  for (std::uint32_t n = 6; n; --n) {
    const auto i = n - 1;
    if (!counters_[i].allocated && (sources[i] & source) &&
        (i < 3 ? 16u : 32u) == bits && scales[i] >= scale) {
      counters_[i].allocated = true;
      return n;
    }
  }
  return -1;
}
std::int32_t IopCounters::refer(std::uint32_t source, std::uint32_t bits,
                                std::uint32_t mode, std::uint32_t mask) {
  materialize();
  for (std::uint32_t i = 0; i < 6; ++i)
    if (counters_[i].allocated && (sources[i] & source) &&
        (i < 3 ? 16u : 32u) == bits &&
        (counters_[i].mode & mask) == (mode & mask))
      return i + 1;
  return 0;
}
bool IopCounters::release(std::uint32_t id) {
  if (!allocated(id))
    return false;
  counters_[id - 1].allocated = false;
  return true;
}
std::uint32_t IopCounters::divisor(std::uint32_t i) const {
  if (i == 2)
    return counters_[i].mode & 0x200 ? 8 : 1;
  if (i >= 4)
    return std::array<std::uint32_t, 4>{1, 8, 16,
                                        256}[(counters_[i].mode >> 13) & 3];
  return 1;
}
std::uint64_t IopCounters::edges(std::uint32_t i, std::uint64_t tick) const {
  const auto external = counters_[i].mode & 0x100;
  if (external && i == 0)
    return static_cast<unsigned __int128>(tick) * 13500000 / clock_hz;
  if (external && (i == 1 || i == 3))
    return static_cast<unsigned __int128>(tick - raster_epoch_) * hsync_n_ /
           (clock_hz * hsync_d_);
  return tick;
}
std::uint32_t IopCounters::read(std::uint32_t at, std::uint32_t width,
                                std::uint32_t &out) {
  auto i = index(at);
  if (!i || (width != 4 && !(width == 2 && *i < 3)))
    return REEMOTION_RUNTIME_UNSUPPORTED;
  materialize();
  auto &counter = counters_[*i];
  switch (at - address(*i)) {
  case 0:
    out = counter.count;
    break;
  case 4:
    out = counter.mode;
    counter.mode &= ~0x1800u;
    break;
  case 8:
    out = counter.target;
    break;
  }
  return 0;
}
std::uint32_t IopCounters::write(std::uint32_t at, std::uint32_t width,
                                 std::uint32_t value) {
  auto i = index(at);
  if (!i || (width != 4 && !(width == 2 && *i < 3)))
    return REEMOTION_RUNTIME_UNSUPPORTED;
  if (at - address(*i) == 4) {
    // Ungated, pulse IRQ profile. Undefined/gated/toggle modes remain explicit
    // gaps.
    if (value & ~0x6378u ||
        ((*i != 0 && *i != 1 && *i != 3) && (value & 0x100)) ||
        (*i < 4 && (value & 0x6000)) || (*i != 2 && (value & 0x200)))
      return REEMOTION_RUNTIME_UNSUPPORTED;
  }
  materialize();
  deadlines_valid_ = false;
  auto &counter = counters_[*i];
  if (at - address(*i) == 4) {
    counter.mode = value;
    counter.count = counter.phase = 0;
    counter.fired = false;
  } else if (at - address(*i) == 0) {
    counter.count = value & static_cast<std::uint32_t>(modulus(*i) - 1);
    counter.phase = 0;
  } else {
    counter.target = value & static_cast<std::uint32_t>(modulus(*i) - 1);
  }
  return 0;
}
std::uint32_t IopCounters::advance(std::uint64_t now) {
  if (now <= observed_tick_)
    return 0;
  const auto next = next_event(UINT32_MAX);
  observed_tick_ = now;
  // No interrupt may become visible before the exact earliest deadline.
  // Count/target/overflow observations still settle all elapsed edges below.
  return next && next <= now ? materialize() : 0;
}
std::uint32_t IopCounters::materialize() {
  const auto now = observed_tick_;
  if (now == tick_)
    return 0;
  deadlines_valid_ = false;
  std::uint32_t pending{};
  for (std::uint32_t i = 0; i < 6; ++i) {
    auto &counter = counters_[i];
    const auto delta = edges(i, now) - edges(i, tick_);
    const auto scale = divisor(i);
    const auto tail = delta % scale + counter.phase;
    const auto increment = delta / scale + tail / scale;
    counter.phase = tail % scale;
    if (!increment)
      continue;
    const auto compare = distance(counter.count, counter.target, i);
    const auto wrap = modulus(i) - counter.count;
    const bool target = increment >= compare;
    const bool reset = counter.mode & 8;
    const bool overflow =
        increment >= wrap && (!reset || !target || wrap <= compare);
    if (target)
      counter.mode |= 0x800;
    if (overflow)
      counter.mode |= 0x1000;
    if (((target && (counter.mode & 0x10)) ||
         (overflow && (counter.mode & 0x20))) &&
        (!counter.fired || (counter.mode & 0x40))) {
      pending |= 1u << lines[i];
      counter.fired = true;
    }
    if (target && reset) {
      const auto period = counter.target ? counter.target : modulus(i);
      counter.count = (increment - compare) % period;
    } else {
      counter.count = (counter.count + (increment % modulus(i))) % modulus(i);
    }
  }
  tick_ = now;
  return pending;
}
std::uint64_t IopCounters::next_event(std::uint32_t mask) const {
  update_deadlines();
  std::uint64_t next{};
  for (std::uint32_t i = 0; i < 6; ++i)
    if ((mask & (1u << lines[i])) && deadlines_[i] &&
        (!next || deadlines_[i] < next))
      next = deadlines_[i];
  return next;
}
void IopCounters::update_deadlines() const {
  if (deadlines_valid_)
    return;
  deadlines_.fill(0);
  for (std::uint32_t i = 0; i < 6; ++i) {
    const auto &counter = counters_[i];
    if ((counter.fired && !(counter.mode & 0x40)) || !(counter.mode & 0x30))
      continue;
    auto needed = counter.mode & 0x10
                      ? distance(counter.count, counter.target, i)
                      : UINT64_MAX;
    const auto wrap = modulus(i) - counter.count;
    const bool reaches_wrap =
        !(counter.mode & 8) || !counter.target ||
        wrap <= distance(counter.count, counter.target, i);
    if ((counter.mode & 0x20) && reaches_wrap)
      needed = std::min(needed, modulus(i) - counter.count);
    if (needed == UINT64_MAX)
      continue;
    const auto scale = divisor(i);
    const auto clocks = needed * scale - counter.phase;
    unsigned __int128 due;
    if ((counter.mode & 0x100) && i == 0)
      due = ((static_cast<unsigned __int128>(edges(i, tick_)) + clocks) *
                 clock_hz +
             13500000 - 1) /
            13500000;
    else if ((counter.mode & 0x100) && (i == 1 || i == 3))
      due = raster_epoch_ +
            ((static_cast<unsigned __int128>(edges(i, tick_)) + clocks) *
                 clock_hz * hsync_d_ +
             hsync_n_ - 1) /
                hsync_n_;
    else
      due = static_cast<unsigned __int128>(tick_) + clocks;
    if (due > tick_ && due <= UINT64_MAX)
      deadlines_[i] = due;
  }
  deadlines_valid_ = true;
}
} // namespace reemotion::runtime
