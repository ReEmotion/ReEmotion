#pragma once

#include "reemotion/runtime/abi_constants.h"
#include "reemotion/runtime/gif_paths.hpp"
#include "reemotion/runtime/vu_state.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace reemotion::runtime {
// Device-only, owner-local attempts. Pending GIF work retains its input.
// No CPU state or guest pointers escape
// the execution owner. A failed start is terminal once any VU work committed.
struct VifExecutionPort {
  void *owner{};
  std::uint32_t (*start)(void *, std::uint32_t byte_pc, bool resume){};
  std::uint32_t (*wait_gif)(void *, bool all_paths){};
  bool (*busy)(void *){}; // Optional asynchronous owner; never an EE callback.
  // 5 means pending: retain the current command/payload without replay.
  std::uint32_t (*gif)(void *, GifOperation, std::uint32_t,
                       std::span<const std::byte>){};
};
struct VifProgress {
  std::uint32_t status{}, consumed{};
  bool stalled{};
};

// Streaming VIF command state, independent of DMA packet boundaries. Storage is
// borrowed from the VU owner and must remain stable through the last transfer.
class EeVif {
  std::span<std::uint8_t> micro_, data_;
  VifExecutionPort execution_{};
  std::array<std::byte, 16> pending_{};
  std::array<std::byte, 256> fifo_{};
  std::array<std::uint32_t, 4> row_{}, col_{};
  std::uint32_t unit_{}, code_{}, cycle_{0x101}, mode_{}, mask_{}, mark_{};
  std::uint32_t base_{}, offset_{}, tops_{}, top_{}, itops_{}, itop_{};
  std::uint32_t remaining_{}, destination_{}, cycle_position_{};
  std::uint32_t pending_size_{}, needed_{4}, payload_bytes_{}, padding_{};
  std::uint32_t error_mask_{};
  std::uint32_t input_bytes_{}, fifo_size_{};
  bool payload_{}, failed_{}, marked_{}, dbf_{};
  bool irq_after_{}, interrupt_{}, irq_stall_{}, reverse_{}, gif_stall_{};

  std::uint32_t command();
  std::uint32_t commit_payload();
  void finish_command();
  bool filling() const;
  void prepare_element();
  void complete_irq();

public:
  static constexpr std::uint32_t vu0_memory_bytes = REEMOTION_VU0_MEMORY_BYTES;
  static constexpr std::uint32_t vu1_memory_bytes = REEMOTION_VU1_MEMORY_BYTES;
  explicit EeVif(std::uint32_t unit = 0) : unit_(unit) {}
  bool bind(std::span<std::uint8_t> micro, std::span<std::uint8_t> data,
            VifExecutionPort execution = {});
  // A synchronous command stream can stop midway through a payload. Completed
  // commands/elements stay committed on failure; failures latch until reset.
  // A full retained FIFO rejects input before effects. Stream failure is
  // terminal, never a retry hint; an IRQ stall is successful acceptance.
  std::uint32_t feed(std::span<const std::byte> bytes);
  // DMA retains the unconsumed suffix itself. Unlike feed(), consume() does
  // not move arbitrary DMA payloads into the small hardware FIFO.
  VifProgress consume(std::span<const std::byte> bytes);
  bool reverse() const noexcept { return reverse_; }
  bool interrupt() const noexcept { return interrupt_; }
  bool stalled() const noexcept { return irq_stall_; }
  ReEmotionVuVifInputs inputs() const noexcept { return {top_, itop_}; }
  std::uint32_t read(std::uint32_t register_offset, std::uint32_t &out) const;
  std::uint32_t write(std::uint32_t register_offset, std::uint32_t value);
  void reset();
  // Drop only retained stream/FIFO decoding, preserving configuration and IRQ.
  void discard_input();
};
} // namespace reemotion::runtime
