#include "spu2.hpp"
#include "Iop_Spu2.h"
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>

namespace reemotion::runtime::detail {
struct Spu2::Synth {
  Iop::CSpuSampleCache cache;
  Iop::CSpuIrqWatcher irq;
  Iop::CSpuBase core0, core1;
  Iop::CSpu2 regs;
  explicit Synth(std::uint8_t *ram)
      : core0(ram, 2 * 1024 * 1024, &cache, &irq, 0),
        core1(ram, 2 * 1024 * 1024, &cache, &irq, 1), regs(core0, core1) {
    core0.SetDestinationSamplingRate(48000);
    core1.SetDestinationSamplingRate(48000);
    regs.GetCore(0)->SetBaseSamplingRate(48000);
    regs.GetCore(1)->SetBaseSamplingRate(48000);
  }
};
Spu2::Spu2() : synth_(std::make_unique<Synth>(sound_ram_.data())) {}
Spu2::~Spu2() = default;
std::uint32_t Spu2::irq_mask() const {
  return (synth_->core0.GetIrqPending() ? 1u : 0u) |
         (synth_->core1.GetIrqPending() ? 2u : 0u);
}
void Spu2::render(std::span<std::int16_t> samples) {
  profiling::SegmentScope segment(profiling::PointKind::audio,
                                  samples.size() / 2);
  if (samples.size() % 2 || samples.size() > 512)
    return;
  std::array<std::int16_t, 512> other{};
  synth_->core0.Render(samples.data(), samples.size());
  if (synth_->core1.IsEnabled()) {
    synth_->core1.Render(other.data(), samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
      Iop::CSpuBase::MixSamples(samples[i],
                                i % 2 ? synth_->core1.m_extInputVolR
                                      : synth_->core1.m_extInputVolL,
                                &other[i]);
      samples[i] = other[i];
    }
  }
}
namespace {
constexpr auto unsupported = REEMOTION_RUNTIME_UNSUPPORTED;
bool sound_register(std::uint32_t at) {
  if (at >= 0x760 && at < 0x7b0)
    return true;
  if (at == 0x7c0 || at == 0x7c2 || at == 0x7c6 || at == 0x7c8 || at == 0x7ca)
    return true;
  if (at >= 0x760)
    return false;
  const auto offset = at & ~0x400u;
  return offset < 0x1b2 || (offset >= 0x1c0 && offset <= 0x344);
}
} // namespace
void Spu2::reset() {
  synth_ = std::make_unique<Synth>(sound_ram_.data());
  sound_registers_.fill(0);
  transfer_.fill(0);
  pending_key_on_.fill(0);
  std::fill(sound_ram_.begin(), sound_ram_.end(), 0);
}
std::uint32_t Spu2::read(std::uint32_t address, std::uint32_t width,
                         std::uint32_t &out) {
  if (address < 0x1f900000 || address > 0x1f9007ff || width != 2 ||
      (address & 1))
    return unsupported;
  const auto at = address - 0x1f900000;
  if (!sound_register(at))
    return unsupported;
  const auto core = (at & 0x400) ? 1u : 0u, offset = at & ~0x400u;
  if (at == 0x7c2) {
    out = synth_->regs.ReadRegister(address);
  } else if (offset == 0x344) {
    // Selected Play! functional status: reflects configured DMA mode, not a
    // fabricated transfer-completion interrupt.
    out = sound_registers_[(core * 0x400 + 0x19a) / 2] & 0x30 ? 0x80 : 0;
  } else if (offset == 0x1ac) {
    if ((sound_registers_[(core * 0x400 + 0x19a) / 2] & 0x30) != 0x30)
      return unsupported;
    const auto pos = transfer_[core];
    out = sound_ram_[pos] |
          (std::uint32_t(sound_ram_[(pos + 1) & 0x1fffff]) << 8);
    transfer_[core] = (pos + 2) & 0x1fffff;
    (core ? synth_->core1 : synth_->core0).SetTransferAddress(transfer_[core]);
  } else if (offset == 0x1a8 || offset == 0x1aa) {
    out = offset == 0x1a8 ? transfer_[core] >> 17
                          : (transfer_[core] >> 1) & 0xffff;
  } else {
    out = (offset < 0x180 || (offset >= 0x1c0 && offset < 0x2e0) ||
           offset == 0x340 || offset == 0x342)
              ? synth_->regs.ReadRegister(address)
              : sound_registers_[at / 2];
  }
  return 0;
}
std::uint32_t Spu2::write(std::uint32_t address, std::uint32_t width,
                          std::uint32_t value) {
  if (address < 0x1f900000 || address > 0x1f9007ff || width != 2 ||
      (address & 1))
    return unsupported;
  const auto at = address - 0x1f900000;
  if (!sound_register(at))
    return unsupported;
  const auto core = (at & 0x400) ? 1u : 0u, offset = at & ~0x400u;
  value &= 0xffff;
  // Automatic DMA requires a transfer engine; command acceptance alone must
  // not publish completion.
  if (offset == 0x1b0 && value && value != (1u << core))
    return unsupported;
  if (offset == 0x344 || at == 0x7c2)
    return unsupported;
  if (offset >= 0x1a0 && offset <= 0x1a6) {
    const auto high = (offset & 2) != 0;
    const auto mask = (value & (high ? 0xffu : 0xffffu)) << (high ? 16 : 0);
    if (offset < 0x1a4) {
      pending_key_on_[core] |= mask;
      sound_registers_[(core * 0x400 + 0x340 + (high ? 2 : 0)) / 2] &= ~value;
    } else {
      // Before any audio sample execution, key-off cancels pending key-on.
      // This models LIBSD's initial silent-voice setup without fabricating
      // sample execution, ENDX, or an audio interrupt.
      pending_key_on_[core] &= ~mask;
    }
  } else if (offset == 0x1ac) {
    // LIBSD stages its initialization sample before selecting manual transfer.
    // Like Play!'s functional WriteWord path, PIO writes own real sound RAM
    // independently of the control mode; no DMA completion is implied.
    const auto pos = transfer_[core];
    sound_ram_[pos] = value;
    sound_ram_[(pos + 1) & 0x1fffff] = value >> 8;
    transfer_[core] = (pos + 2) & 0x1fffff;
  } else if (offset == 0x1a8) {
    transfer_[core] = ((value & 15) << 17) | (transfer_[core] & 0x1ffff);
  } else if (offset == 0x1aa) {
    transfer_[core] = (transfer_[core] & 0x1e0000) | (value << 1);
  } else if (offset == 0x340 || offset == 0x342) {
    sound_registers_[at / 2] &= ~value;
    synth_->regs.WriteRegister(address, value);
    return 0;
  }
  synth_->regs.WriteRegister(address, value);
  sound_registers_[at / 2] = value;
  return 0;
}
std::uint32_t Spu2::dma(std::uint32_t core, bool to_sound,
                        std::span<std::byte> bytes, std::uint32_t &consumed) {
  consumed = 0;
  if (core > 1 || bytes.empty() || bytes.size() > 4096 || bytes.size() % 4)
    return unsupported;
  auto &engine = core ? synth_->core1 : synth_->core0;
  if (sound_registers_[(core * 0x400 + 0x1b0) / 2]) {
    if (!to_sound || engine.GetTransferAddress() != 0)
      return unsupported;
    consumed = engine.ReceiveDma(reinterpret_cast<std::uint8_t *>(bytes.data()),
                                 4, bytes.size() / 4, 0) *
               4;
    return 0;
  }
  const auto control = sound_registers_[(core * 0x400 + 0x19a) / 2];
  if (!(control & 0x30))
    return 0; // Stopped transfer mode: no data or completion is fabricated.
  // IRQ enable is independent of DMA mode. The live synthesizer already
  // handles sound IRQs; enabling them must not reject an ordinary transfer.
  if ((control & 0x30) != (to_sound ? 0x20 : 0x30))
    return unsupported;
  for (auto &byte : bytes) {
    auto &sample = sound_ram_[transfer_[core]];
    if (to_sound)
      sample = std::to_integer<std::uint8_t>(byte);
    else
      byte = std::byte(sample);
    transfer_[core] = (transfer_[core] + 1) & 0x1fffff;
  }
  engine.SetTransferAddress(transfer_[core]);
  consumed = bytes.size();
  return 0;
}
} // namespace reemotion::runtime::detail
