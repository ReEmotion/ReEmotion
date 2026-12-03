#pragma once
#include <cstdint>

namespace reemotion::runtime::iop_kernel_cycles {
// bios-functional-v1: original Japan1.00 ROM instruction paths, at the pinned
// PCSX2 recompiler's one cycle per ordinary word. Includes the import J/slot
// which Runtime intercepts, not the caller JAL/slot which already executed.
// Call only after RAM/length validation (at most 2MiB). This is a functional
// HLE charge, not hardware cache/pipeline or interruptible kernel execution.
constexpr std::uint32_t copy(std::uint32_t dst, std::uint32_t src,
                             std::uint32_t size) {
  if (!dst)
    return 1; // Runtime's null-RAM semantics are not the measured BIOS path.
  if ((dst | src | size) & 3)
    return 18 + 6 * size;
  if (!size)
    return 25;
  const auto remainder = (size / 4) & 3;
  return 29 + 12 * (size / 16) + 7 * remainder + (remainder ? 2 : 0);
}
constexpr std::uint32_t fill(std::uint32_t dst, std::uint32_t value,
                             std::uint32_t size) {
  if (!dst)
    return 1;
  if (value)
    return 14 + 4 * size;
  if ((dst | size) & 3)
    return 18 + 4 * size;
  if (!size)
    return 25;
  const auto remainder = (size / 4) & 3;
  return 29 + 7 * (size / 16) + 5 * remainder + (remainder ? 2 : 0);
}
// Original memmove has six instructions per byte in either direction.
constexpr std::uint32_t move(std::uint32_t dst, std::uint32_t src,
                             std::uint32_t size) {
  if (!dst)
    return 1;
  return size ? 12 + 6 * size : (dst < src ? 11 : 12);
}
} // namespace reemotion::runtime::iop_kernel_cycles
