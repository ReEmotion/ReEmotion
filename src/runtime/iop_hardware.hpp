#pragma once
#include "iop_sio2.hpp"
#include "reemotion/runtime/audio.hpp"
#include "reemotion/support/profiling.hpp"
#include "reemotion/support/result.hpp"
#include "spu2.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace reemotion::runtime {
// EE/IOP owns DMAC, guest memory and SPU2 including sound RAM and synthesis.
class IopHardware {
public:
  IopHardware();
  ~IopHardware();
  Result<void> initialize(std::shared_ptr<AudioBuffer> = {});
  void finish(); // Terminal; publishes owner-local sound statistics.
  void reset();
  static bool owns(std::uint32_t);
  std::uint32_t read(std::uint32_t, std::uint32_t, std::uint32_t &,
                     std::uint64_t tick = UINT64_MAX);
  std::uint32_t write(std::uint32_t, std::uint32_t, std::uint32_t,
                      std::uint64_t tick = 0);
  std::uint32_t advance_dma(std::uint64_t tick, std::span<std::byte> ram);
  std::uint64_t dma_deadline() const;
  std::uint64_t next_event() const;
  std::uint64_t dma_interrupts() const;
  bool dma_irq() const;
  std::uint32_t sound_interrupt() const { return sound_irq_ ? (1u << 9) : 0; }
  bool take_sio2_interrupt() { return sio2_.take_interrupt(); }
  Result<void> attach_cards(const std::filesystem::path &root) {
    return sio2_.attach_cards(root);
  }
  bool card_connected(unsigned port) const {
    return sio2_.card_connected(port);
  }
  bool set_pad_input(std::uint32_t port, PadInput input,
                     std::uint64_t frame = UINT64_MAX) {
    return sio2_.set_pad_input(port, input, frame);
  }
  bool configure_slice(std::uint32_t channel, std::uint32_t address,
                       std::uint32_t words, std::uint32_t blocks,
                       std::uint32_t direction);
  std::uint32_t start_dma(std::uint32_t channel, std::uint64_t tick);
  void enable_dma_interrupt(std::uint32_t line, bool enabled);
  void acknowledge_dma_interrupt(std::uint32_t line);
  std::array<std::uint32_t, 13> dma_configuration{};

private:
  bool initialized_{};
  std::shared_ptr<AudioBuffer> audio_;
  detail::Spu2 sound_;
  profiling::RuntimeCounters audio_profile_;
  std::array<std::int16_t, 512> pcm_pending_{};
  unsigned pcm_at_{};
  bool failed_{};
  std::uint64_t sound_tick_{};
  bool sound_active_{};
  std::array<bool, 2> sound_irq_enabled_{};
  std::uint32_t sound_irq_{};
  std::uint32_t advance_sound(std::uint64_t);
  std::array<std::uint32_t, 18> ssbus_{};
  std::array<std::uint32_t, 3> priority_{};
  std::array<std::uint32_t, 2> dicr_{};
  struct Dma {
    std::uint32_t madr{}, bcr{}, chcr{}, block_words{}, remaining{}, partial{};
    std::uint64_t due{};
    bool waiting_mode{};
  };
  std::array<Dma, 4> dma_{};
  IopSio2 sio2_;
  std::uint32_t dma_words(std::uint32_t channel) const;
};
} // namespace reemotion::runtime
