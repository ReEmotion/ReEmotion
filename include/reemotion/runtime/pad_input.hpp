#pragma once
#include <array>
#include <cstdint>

namespace reemotion::runtime {
// Logical pressed bits, in SDK PAD_* order. The serial device converts them to
// active-low, low-byte-first wire data. This is a value, never shared guest
// RAM.
enum class PadButton : std::uint16_t {
  select = 1 << 0,
  l3 = 1 << 1,
  r3 = 1 << 2,
  start = 1 << 3,
  up = 1 << 4,
  right = 1 << 5,
  down = 1 << 6,
  left = 1 << 7,
  l2 = 1 << 8,
  r2 = 1 << 9,
  l1 = 1 << 10,
  r1 = 1 << 11,
  triangle = 1 << 12,
  circle = 1 << 13,
  cross = 1 << 14,
  square = 1 << 15
};
struct PadInput {
  bool connected{};
  std::uint16_t pressed{};
  // Right X/Y, left X/Y. Keyboard bindings leave both sticks centered.
  std::array<std::uint8_t, 4> sticks{128, 128, 128, 128};
  // Host-only cumulative press counts preserve taps across coalesced snapshots.
  // Counts reset to zero when reset_generation changes (e.g. focus loss).
  // The serial endpoint retains new presses until an actual button read, with
  // a minimum guest-field window when its owner supplies a field count.
  std::array<std::uint32_t, 16> press_counts{};
  std::uint32_t reset_generation{};
};
// Borrowed through execution/disconnect. Called only by the EE/IOP owner;
// cross-thread state publication remains the host's existing LatestSnapshot.
struct PadInputSource {
  const void *owner{};
  PadInput (*sample)(const void *) noexcept {};
};
} // namespace reemotion::runtime
