#include "iop_sio2.hpp"
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/support/logger.hpp"
#include <algorithm>

namespace reemotion::runtime {
namespace {
constexpr auto unsupported = REEMOTION_RUNTIME_UNSUPPORTED;
}
bool IopSio2::owns(std::uint32_t address) {
  return address >= 0x1f808200 && address <= 0x1f808280;
}
void IopSio2::reset_queue() {
  command_ = input_size_ = receive_ = receive_offset_ = 0;
  status_ = tx_bytes_ = rx_bytes_ = 0;
  response_size_.fill(0);
  notified_ = false;
}
void IopSio2::reset() {
  reset_queue();
  commands_.fill(0);
  port_control_.fill(0);
  control_ = interrupt_ = 0;
  for (auto &pad : pads_)
    pad.reset();
  for (auto &card : cards_)
    card.reset();
}
Result<void> IopSio2::attach_cards(const std::filesystem::path &root) {
  auto first = IopMemoryCard::open(root / "Mcd001.ps2");
  if (!first)
    return failure(first.error());
  auto second = IopMemoryCard::open(root / "Mcd002.ps2");
  if (!second)
    return failure(second.error());
  cards_ = {std::move(*first), std::move(*second)};
  return {};
}
bool IopSio2::set_pad_input(std::uint32_t port, PadInput input,
                            std::uint64_t frame) {
  if (port >= pads_.size())
    return false;
  pads_[port].set_input(input, frame);
  return true;
}
std::uint32_t IopSio2::process(bool validate_only) {
  if (command_ == commands_.size())
    return 0;
  const auto descriptor = commands_[command_];
  const auto input = (descriptor >> 8) & 511, output = (descriptor >> 18) & 511;
  if (!input || input_size_ < input)
    return 0;
  const auto port = descriptor & 1;
  const bool card = input_[0] == std::byte{0x81} && cards_[port].connected();
  const bool connected =
      card || (input_[0] == std::byte{1} && pads_[port].connected());
  std::fill_n(response_[command_].begin(), output, std::byte{0xff});
  if (connected) {
    if (card && !validate_only)
      support::log(support::LogLevel::debug, "memory-card",
                   "port={} command={:#x} input={} output={}", port,
                   std::to_integer<unsigned>(input_[1]), input, output);
    const auto result =
        card ? cards_[port].exchange(
                   std::span(input_).first(input),
                   std::span(response_[command_]).first(output), validate_only)
             : pads_[port].exchange(
                   std::span(input_).first(input),
                   std::span(response_[command_]).first(output));
    if (result) {
      if (card)
        support::log(support::LogLevel::error, "memory-card",
                     "port={} command={:#x} input={} output={} status={}", port,
                     std::to_integer<unsigned>(input_[1]), input, output,
                     result);
      return result;
    }
  }
  response_size_[command_] = output;
  const auto missing = connected ? 0x1000u : port ? 0x2d000u : 0x1d000u;
  status_ = ((status_ & ~0x300u) | (command_ ? 0x200u : 0x100u)) | missing;
  tx_bytes_ += input;
  ++command_;
  input_size_ = 0;
  return 0;
}
std::uint32_t IopSio2::read(std::uint32_t address, std::uint32_t width,
                            std::uint32_t &value) {
  if (!owns(address))
    return unsupported;
  if (address == 0x1f808264 && (width == 1 || width == 4)) {
    while (receive_ < command_ && receive_offset_ == response_size_[receive_]) {
      ++receive_;
      receive_offset_ = 0;
    }
    if (receive_ == command_)
      return unsupported;
    value =
        std::to_integer<std::uint8_t>(response_[receive_][receive_offset_++]);
    ++rx_bytes_;
    return 0;
  }
  if (width != 4 || (address & 3))
    return unsupported;
  if (address < 0x1f808240)
    value = commands_[(address - 0x1f808200) / 4];
  else if (address < 0x1f808260)
    value = port_control_[(address - 0x1f808240) / 4];
  else
    switch (address) {
    case 0x1f808268:
      value = control_;
      break;
    case 0x1f80826c:
      value = status_;
      break;
    case 0x1f808270:
      value = 15;
      break; // Four idle physical port-status bits.
    case 0x1f808274:
      value = 0;
      break; // No card-specific FIFO operation executed.
    case 0x1f808278:
      value = tx_bytes_;
      break;
    case 0x1f80827c:
      value = rx_bytes_;
      break;
    case 0x1f808280:
      value = interrupt_;
      break;
    default:
      return unsupported;
    }
  return 0;
}
std::uint32_t IopSio2::write(std::uint32_t address, std::uint32_t width,
                             std::uint32_t value) {
  if (!owns(address))
    return unsupported;
  if (address == 0x1f808260 && (width == 1 || width == 4)) {
    if (command_ == commands_.size())
      return unsupported;
    const auto wanted = (commands_[command_] >> 8) & 511;
    if (!wanted || input_size_ >= wanted)
      return unsupported;
    input_[input_size_++] = std::byte(value);
    return process();
  }
  if (width != 4 || (address & 3))
    return unsupported;
  if (address < 0x1f808240) {
    if (address == 0x1f808200)
      reset_queue();
    commands_[(address - 0x1f808200) / 4] = value;
  } else if (address < 0x1f808260) {
    port_control_[(address - 0x1f808240) / 4] = value;
  } else if (address == 0x1f808268) {
    control_ = value;
    if (!(value & 1) && (value & 12))
      reset_queue();
  } else if (address == 0x1f808280) {
    interrupt_ &= ~value;
  } else
    return unsupported;
  return 0;
}
bool IopSio2::take_interrupt() {
  const bool finished =
      command_ == commands_.size() || !((commands_[command_] >> 8) & 511);
  if (!(control_ & 1) || !finished || notified_)
    return false;
  notified_ = true;
  interrupt_ |= 1;
  return true;
}
std::uint32_t IopSio2::dma(bool input, std::span<std::byte> bytes,
                           std::uint32_t block_bytes, std::uint32_t &consumed) {
  consumed = 0;
  if (!block_bytes || block_bytes > 4096 || bytes.size() % block_bytes)
    return unsupported;
  const auto blocks = bytes.size() / block_bytes;
  // Check the whole admitted chunk before effects; partial readiness is retried
  // by the DMAC after the other serial channel makes actual progress.
  if (input) {
    if (input_size_ || blocks > commands_.size() - command_)
      return unsupported;
    for (std::uint32_t i = 0; i < blocks; ++i) {
      const auto wanted = (commands_[command_ + i] >> 8) & 511;
      if (!wanted || wanted > block_bytes)
        return unsupported;
    }
    // Include controller configuration in the staged transaction: malformed
    // later commands cannot leave an accepted prefix liable to DMA replay.
    auto staged = *this;
    for (std::uint32_t i = 0; i < blocks; ++i) {
      staged.input_size_ = (commands_[staged.command_] >> 8) & 511;
      std::copy_n(bytes.begin() + i * block_bytes, staged.input_size_,
                  staged.input_.begin());
      if (const auto result = staged.process(true))
        return result;
    }
    // All command shapes/ranges/checksums passed without file effects. Commit
    // once in order; an actual host I/O failure is terminal, never retried.
    for (std::uint32_t i = 0; i < blocks; ++i) {
      input_size_ = (commands_[command_] >> 8) & 511;
      std::copy_n(bytes.begin() + i * block_bytes, input_size_, input_.begin());
      if (const auto result = process())
        return result;
    }
  } else {
    if (receive_offset_)
      return unsupported;
    if (blocks > command_ - receive_)
      return 0;
    for (std::uint32_t i = 0; i < blocks; ++i)
      if (response_size_[receive_ + i] > block_bytes)
        return unsupported;
    for (std::uint32_t i = 0; i < blocks; ++i) {
      const auto size = response_size_[receive_];
      std::copy_n(response_[receive_].begin(), size,
                  bytes.begin() + i * block_bytes);
      rx_bytes_ += size;
      ++receive_;
    }
  }
  consumed = bytes.size();
  return 0;
}
} // namespace reemotion::runtime
