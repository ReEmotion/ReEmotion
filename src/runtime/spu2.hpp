#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace reemotion::runtime::detail {
// Product state belongs to the EE/IOP owner. Independent sound fixtures may
// own another instance on their test worker. No guest RAM is borrowed.
class Spu2 {
public:
  Spu2();
  ~Spu2();
  void render(std::span<std::int16_t>);
  std::uint32_t irq_mask() const;
  void reset();
  std::uint32_t read(std::uint32_t, std::uint32_t, std::uint32_t &);
  std::uint32_t write(std::uint32_t, std::uint32_t, std::uint32_t);
  std::uint32_t dma(std::uint32_t core, bool to_sound, std::span<std::byte>,
                    std::uint32_t &consumed);

private:
  std::array<std::uint16_t, 1024> sound_registers_{};
  std::array<std::uint32_t, 2> transfer_{};
  std::array<std::uint32_t, 2> pending_key_on_{};
  std::array<std::uint8_t, 2 * 1024 * 1024> sound_ram_{};
  struct Synth;
  std::unique_ptr<Synth> synth_;
};
} // namespace reemotion::runtime::detail
