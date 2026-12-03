#pragma once
#include "iop_memory_card.hpp"
#include "iop_pad.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace reemotion::runtime {
// EE/IOP-owner serial bus. Devices remain absent until explicitly attached.
class IopSio2 {
public:
  void reset();
  Result<void> attach_cards(const std::filesystem::path &);
  bool card_connected(unsigned port) const {
    return port < 2 && cards_[port].connected();
  }
  bool set_pad_input(std::uint32_t port, PadInput input,
                     std::uint64_t frame = UINT64_MAX);
  static bool owns(std::uint32_t address);
  std::uint32_t read(std::uint32_t address, std::uint32_t width,
                     std::uint32_t &);
  std::uint32_t write(std::uint32_t address, std::uint32_t width,
                      std::uint32_t);
  std::uint32_t dma(bool input, std::span<std::byte> bytes,
                    std::uint32_t block_bytes, std::uint32_t &consumed);
  bool take_interrupt();

private:
  std::array<std::uint32_t, 16> commands_{};
  std::array<std::uint32_t, 8> port_control_{};
  std::array<std::byte, 512> input_{};
  std::array<std::array<std::byte, 512>, 16> response_{};
  std::array<std::uint32_t, 16> response_size_{};
  std::uint32_t command_{}, input_size_{}, receive_{}, receive_offset_{};
  std::uint32_t control_{}, status_{}, interrupt_{}, tx_bytes_{}, rx_bytes_{};
  bool notified_{};
  std::array<IopPad, 2> pads_{};
  std::array<IopMemoryCard, 2> cards_{};
  void reset_queue();
  std::uint32_t process(bool validate_only = false);
};
} // namespace reemotion::runtime
