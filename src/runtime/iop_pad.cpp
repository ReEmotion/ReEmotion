#include "iop_pad.hpp"
#include "reemotion/runtime/abi_constants.h"
#include <algorithm>

namespace reemotion::runtime {
void IopPad::reset() {
  pending_presses_ = 0;
  delivered_presses_ = 0;
  mode_ = 0x41;
  config_ = locked_ = false;
  mask_ = {0xff, 0xff, 3};
  actuators_.fill(0xff);
  motors_.fill(0);
}
void IopPad::set_input(PadInput input, std::uint64_t frame) {
  if (input.connected != input_.connected)
    reset();
  if (input.reset_generation != input_.reset_generation) {
    pending_presses_ = 0;
    delivered_presses_ = 0;
    input_.press_counts.fill(0);
  }
  input_frame_ = frame;
  // PADMAN can poll several times before EE consumes its DMA snapshot. Keep
  // a delivered tap for two real guest fields, independently of host stalls.
  if (frame != UINT64_MAX && pending_presses_)
    for (unsigned bit = 0; bit < press_until_.size(); ++bit)
      if ((delivered_presses_ & (1u << bit)) && frame >= press_until_[bit]) {
        pending_presses_ &= ~(1u << bit);
        delivered_presses_ &= ~(1u << bit);
      }
  if (input.connected)
    for (unsigned bit = 0; bit < input.press_counts.size(); ++bit)
      if (input.press_counts[bit] != input_.press_counts[bit]) {
        pending_presses_ |= 1u << bit;
        delivered_presses_ &= ~(1u << bit);
        press_until_[bit] = frame > UINT64_MAX - 2 ? UINT64_MAX : frame + 2;
      }
  input_ = input;
}
std::uint32_t IopPad::exchange(std::span<const std::byte> request,
                               std::span<std::byte> response) {
  constexpr auto unsupported = REEMOTION_RUNTIME_UNSUPPORTED;
  if (request.size() < 3 || request[0] != std::byte{1})
    return unsupported;
  const auto command = std::to_integer<std::uint8_t>(request[1]);
  const auto arg = [&](std::size_t i) {
    return i < request.size() ? std::to_integer<std::uint8_t>(request[i]) : 0u;
  };
  // Validate before changing configuration. Unknown protocols are not silently
  // acknowledged. Short clocks may read a prefix of a valid response.
  switch (command) {
  case 0x42:
    break;
  case 0x43:
    if (request.size() < 4)
      return unsupported;
    break;
  case 0x40:
  case 0x41:
  case 0x45:
  case 0x47:
    break;
  case 0x44:
    if (request.size() < 5)
      return unsupported;
    break;
  case 0x46:
  case 0x4c:
    if (request.size() < 4)
      return unsupported;
    break;
  case 0x4d:
    if (request.size() < 9)
      return unsupported;
    break;
  case 0x4f:
    if (request.size() < 6)
      return unsupported;
    break;
  default:
    return unsupported;
  }
  std::array<std::uint8_t, 21> packet{};
  packet[0] = 0xff;
  packet[1] = config_ ? 0xf3 : mode_;
  packet[2] = 0x5a;
  std::uint32_t count = 9;
  const auto payload = [&](std::array<std::uint8_t, 6> bytes) {
    std::copy(bytes.begin(), bytes.end(), packet.begin() + 3);
  };
  switch (command) {
  case 0x40:
    payload({0, 0, 2, 0, 0, 0x5a});
    break;
  case 0x41:
    if (mode_ != 0x41)
      payload({mask_[0], mask_[1], mask_[2], 0, 0, 0x5a});
    break;
  case 0x42: {
    const auto pressed = input_.pressed | pending_presses_;
    const auto released = static_cast<std::uint16_t>(~pressed);
    packet[3] = released;
    packet[4] = released >> 8;
    std::copy(input_.sticks.begin(), input_.sticks.end(), packet.begin() + 5);
    // Pressure byte order follows DS2/PCSX2: right, left, up, down. Play!'s
    // left/right comments differ; retain an independent literal regression.
    constexpr std::array<unsigned, 12> bits{5,  7,  4,  6,  12, 13,
                                            14, 15, 10, 11, 8,  9};
    for (std::size_t i = 0; i < bits.size(); ++i)
      packet[9 + i] = (pressed & (1u << bits[i])) ? 255 : 0;
    count = mode_ == 0x41 ? 5 : mode_ == 0x73 ? 9 : 21;
    for (std::size_t i = 0; i < motors_.size() && i + 3 < request.size(); ++i)
      motors_[i] = arg(i + 3);
    break;
  }
  case 0x43:
    count = config_ ? 9 : mode_ == 0x41 ? 5 : mode_ == 0x73 ? 9 : 21;
    config_ = arg(3) != 0;
    break;
  case 0x44:
    mode_ = arg(3) ? 0x73 : 0x41;
    locked_ = arg(4) == 3;
    break;
  case 0x45:
    payload({3, 2, static_cast<std::uint8_t>(mode_ != 0x41), 2, 1, 0});
    break;
  case 0x46:
    payload(arg(3) ? std::array<std::uint8_t, 6>{0, 0, 1, 1, 1, 0x14}
                   : std::array<std::uint8_t, 6>{0, 0, 1, 2, 0, 0x0a});
    break;
  case 0x47:
    payload({0, 0, 2, 0, 1, 0});
    break;
  case 0x4c:
    payload({0, 0, 0, static_cast<std::uint8_t>(arg(3) ? 7 : 4), 0, 0});
    break;
  case 0x4d:
    payload(actuators_);
    for (std::size_t i = 0; i < actuators_.size(); ++i)
      actuators_[i] = arg(i + 3);
    break;
  case 0x4f:
    for (std::size_t i = 0; i < mask_.size(); ++i)
      mask_[i] = arg(i + 3);
    mode_ = mask_ == std::array<std::uint8_t, 3>{0xff, 0xff, 3} ? 0x79
            : mask_ == std::array<std::uint8_t, 3>{0x3f, 0, 0}  ? 0x73
                                                                : 0x41;
    payload({0, 0, 0, 0, 0, 0x5a});
    break;
  }
  std::fill(response.begin(), response.end(), std::byte{0xff});
  for (std::size_t i = 0; i < std::min<std::size_t>(count, response.size());
       ++i)
    response[i] = std::byte(packet[i]);
  if (command == 0x42 && response.size() >= 5) {
    if (input_frame_ != UINT64_MAX)
      for (unsigned bit = 0; bit < press_until_.size(); ++bit)
        if ((pending_presses_ & ~delivered_presses_) & (1u << bit))
          press_until_[bit] =
              input_frame_ > UINT64_MAX - 2 ? UINT64_MAX : input_frame_ + 2;
    delivered_presses_ |= pending_presses_;
    if (input_frame_ == UINT64_MAX)
      pending_presses_ = delivered_presses_ = 0;
  }
  return 0;
}
} // namespace reemotion::runtime
