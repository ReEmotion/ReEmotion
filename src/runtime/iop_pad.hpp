#pragma once
#include "reemotion/runtime/pad_input.hpp"
#include <cstddef>
#include <span>

namespace reemotion::runtime {
// Owner-confined DS2 serial protocol; no host callback, pointer or guest RAM.
class IopPad {
public:
  void set_input(PadInput, std::uint64_t frame = UINT64_MAX);
  void reset();
  bool connected() const { return input_.connected; }
  std::uint32_t exchange(std::span<const std::byte>, std::span<std::byte>);

private:
  PadInput input_{};
  std::uint16_t pending_presses_{};
  std::uint16_t delivered_presses_{};
  std::uint64_t input_frame_ = UINT64_MAX;
  std::array<std::uint64_t, 16> press_until_{};
  std::uint8_t mode_{0x41};
  bool config_{}, locked_{};
  std::array<std::uint8_t, 3> mask_{0xff, 0xff, 3};
  std::array<std::uint8_t, 6> actuators_{0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  std::array<std::uint8_t, 6> motors_{};
};
} // namespace reemotion::runtime
