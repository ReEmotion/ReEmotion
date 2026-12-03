#include "iop_hardware.hpp"
#include "reemotion/runtime/abi_constants.h"
#include <algorithm>
#include <optional>

namespace reemotion::runtime {
namespace {
constexpr auto unsupported = REEMOTION_RUNTIME_UNSUPPORTED;
constexpr std::array<std::uint32_t, 4> dma_channels{4, 7, 11, 12};
constexpr std::array<std::uint32_t, 4> dma_lines{36, 40, 44, 45};
constexpr std::array<std::uint32_t, 4> dma_banks{0, 1, 1, 1};
constexpr std::array<std::uint32_t, 4> dma_bits{4, 0, 4, 5};
constexpr std::array<std::uint32_t, 4> dma_bases{0x1f8010c0, 0x1f801500,
                                                 0x1f801540, 0x1f801550};
std::optional<std::uint32_t> bus(std::uint32_t address) {
  if (address >= 0x1f801000 && address <= 0x1f801020 && !(address & 3))
    return (address - 0x1f801000) / 4;
  if (address >= 0x1f801400 && address <= 0x1f801420 && !(address & 3))
    return 9 + (address - 0x1f801400) / 4;
  return {};
}
std::optional<std::uint32_t> priority(std::uint32_t address) {
  if (address == 0x1f8010f0)
    return 0;
  if (address == 0x1f801570)
    return 1;
  if (address == 0x1f8015f0)
    return 2;
  return {};
}
std::optional<std::uint32_t> channel(std::uint32_t address) {
  if (address >= 0x1f8010c0 && address <= 0x1f8010c8)
    return 0;
  if (address >= 0x1f801500 && address <= 0x1f801508)
    return 1;
  if (address >= 0x1f801540 && address <= 0x1f801548)
    return 2;
  if (address >= 0x1f801550 && address <= 0x1f801558)
    return 3;
  return {};
}
std::optional<std::uint32_t> interrupt_register(std::uint32_t address) {
  if (address == 0x1f8010f4)
    return 0;
  if (address == 0x1f801574)
    return 1;
  return {};
}
} // namespace
IopHardware::IopHardware() = default;
IopHardware::~IopHardware() { profiling::publish(audio_profile_.take()); }
void IopHardware::finish() {
  failed_ = true;
  profiling::publish(audio_profile_.take());
  initialized_ = false;
  // Terminal teardown relinquishes the producer; already published host PCM
  // must remain drainable. A later destructor reset must not revoke its
  // generation. Live guest resets still reset the bound output normally.
  audio_.reset();
}
Result<void> IopHardware::initialize(std::shared_ptr<AudioBuffer> audio) {
  if (failed_)
    return failure(
        Error{std::make_error_code(std::errc::operation_not_permitted),
              "Sound hardware has finished"});
  if (!initialized_) {
    audio_ = std::move(audio);
    initialized_ = true;
  }
  return {};
}

void IopHardware::reset() {
  profiling::publish(audio_profile_.take());
  sound_tick_ = 0;
  sound_.reset();
  pcm_pending_.fill(0);
  pcm_at_ = 0;
  if (audio_)
    audio_->reset();
  sound_active_ = false;
  sound_irq_ = 0;
  sound_irq_enabled_.fill(false);
  ssbus_.fill(0);
  priority_.fill(0);
  dma_configuration.fill(0);
  dma_.fill({});
  dicr_.fill(0);
  sio2_.reset();
}
bool IopHardware::owns(std::uint32_t address) {
  return bus(address).has_value() || priority(address).has_value() ||
         channel(address).has_value() ||
         interrupt_register(address).has_value() || IopSio2::owns(address) ||
         (address >= 0x1f900000 && address <= 0x1f90ffff);
}
std::uint32_t IopHardware::read(std::uint32_t address, std::uint32_t width,
                                std::uint32_t &out, std::uint64_t tick) {
  if (tick != UINT64_MAX && address >= 0x1f900000 && address < 0x1f900800)
    if (auto status = advance_sound(tick))
      return status;

  if (IopSio2::owns(address))
    return sio2_.read(address, width, out);
  if (const auto index = bus(address)) {
    if (width != 4)
      return unsupported;
    out = ssbus_[*index];
    return 0;
  }
  if (const auto index = priority(address)) {
    if (width != 4)
      return unsupported;
    auto value = priority_[*index];
    if (*index < 2) {
      const auto start = *index ? 7u : 0u, count = *index ? 6u : 7u;
      for (std::uint32_t n = 0; n < count; ++n)
        value = (value & ~(15u << (4 * n))) |
                ((dma_configuration[start + n] & 15) << (4 * n));
    }
    out = value;
    return 0;
  }
  if (const auto index = channel(address)) {
    const auto &dma = dma_[*index];
    if (width == 2 && ((address & 15) == 4 || (address & 15) == 6)) {
      out = (dma.bcr >> ((address & 2) * 8)) & 0xffff;
      return 0;
    }
    if (width != 4 || (address & 3))
      return unsupported;
    out = (address & 15) == 0   ? dma.madr
          : (address & 15) == 4 ? dma.bcr
                                : dma.chcr;
    return 0;
  }
  if (const auto index = interrupt_register(address)) {
    if (width != 4)
      return unsupported;
    const auto value = dicr_[*index];
    const auto flags = *index ? 0x3fu : 0x7fu;
    const bool pending =
        (value & 0x8000) ||
        ((value & 0x800000) && ((value >> 24) & (value >> 16) & flags));
    out = (value & 0x7fffffff) | (std::uint32_t(pending) << 31);
    return 0;
  }
  if (address >= 0x1f900000 && address < 0x1f900800) {
    if (failed_)
      return REEMOTION_RUNTIME_HOST_FAILURE;
    const auto status = sound_.read(address, width, out);
    sound_irq_ = sound_.irq_mask();
    return status;
  }
  return failed_ ? REEMOTION_RUNTIME_HOST_FAILURE : unsupported;
}
std::uint32_t IopHardware::write(std::uint32_t address, std::uint32_t width,
                                 std::uint32_t value, std::uint64_t tick) {
  if (address >= 0x1f900000 && address < 0x1f900800)
    if (auto status = advance_sound(tick))
      return status;
  if (IopSio2::owns(address)) {
    if (tick > UINT64_MAX - 1024)
      return REEMOTION_RUNTIME_HOST_FAILURE;
    const auto status = sio2_.write(address, width, value);
    if (!status)
      for (std::uint32_t i = 2; i < 4; ++i)
        if (dma_[i].waiting_mode) {
          dma_[i].waiting_mode = false;
          dma_[i].due = tick + dma_words(i);
        }
    return status;
  }
  if (const auto index = bus(address)) {
    if (width != 4)
      return unsupported;
    ssbus_[*index] = value;
    return 0;
  }
  if (const auto index = priority(address)) {
    if (width != 4)
      return unsupported;
    priority_[*index] = value;
    if (*index < 2) {
      const auto start = *index ? 7u : 0u, count = *index ? 6u : 7u;
      for (std::uint32_t n = 0; n < count; ++n)
        dma_configuration[start + n] = (value >> (4 * n)) & 15;
    }
    return 0;
  }
  if (const auto index = channel(address)) {
    auto &dma = dma_[*index];
    if (width == 2 && ((address & 15) == 4 || (address & 15) == 6)) {
      if (dma.chcr & 0x1000000)
        return unsupported;
      const auto shift = (address & 2) * 8;
      dma.bcr = (dma.bcr & ~(0xffffu << shift)) | ((value & 0xffff) << shift);
      return 0;
    }
    if (width != 4 || (address & 3))
      return unsupported;
    const auto offset = address & 15;
    if (offset != 8) {
      if (dma.chcr & 0x1000000)
        return unsupported;
      if (offset == 0)
        dma.madr = value;
      else
        dma.bcr = value;
      return 0;
    }
    if (!(value & 0x1000000)) {
      dma.chcr = value;
      dma.due = 0;
      dma.remaining = 0;
      return 0; // Stop retains earlier data effects; no completion is asserted.
    }
    const auto mode = value & ~1u;
    if (dma.chcr & 0x1000000 ||
        (mode != 0x1000200 && (mode != 0x41000200 || (value & 1))) ||
        !initialized_ || failed_)
      return unsupported;
    const auto block = dma.bcr & 0xffff, count = dma.bcr >> 16;
    const auto bytes = std::uint64_t(block) * count * 4;
    const auto address = dma.madr & 0x1fffffff;
    if (!block || !count ||
        (*index >= 2 && (block > 1024 || bool(value & 1) != (*index == 2))) ||
        (address & 3) || address >= 0x200000 || bytes > 0x200000 - address ||
        tick > UINT64_MAX - 1024)
      return unsupported;
    dma.chcr = value;
    dma.block_words = block;
    dma.remaining = bytes / 4;
    dma.partial = 0;
    dma.waiting_mode = false;
    dma.due = tick + dma_words(*index);
    return 0;
  }
  if (const auto index = interrupt_register(address)) {
    if (width != 4)
      return unsupported;
    const auto flags = *index ? 0x3f000000u : 0x7f000000u;
    dicr_[*index] = (dicr_[*index] & flags & ~value) | (value & 0x00ffffff);
    return 0;
  }
  if (failed_)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  if (address < 0x1f900000 || address >= 0x1f900800)
    return unsupported;
  if (tick > UINT64_MAX - 1024)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  const auto status = sound_.write(address, width, value);
  sound_irq_ = sound_.irq_mask();
  if (!status && (address == 0x1f90019a || address == 0x1f90059a)) {
    sound_irq_enabled_[(address >> 10) & 1] = (value & 0x40) != 0;
    if ((value & 0x8000) && !sound_active_) {
      sound_active_ = true;
      sound_tick_ = tick;
    }
  }
  if (!status)
    for (std::uint32_t i = 0; i < 2; ++i) {
      auto &dma = dma_[i];
      if (dma.waiting_mode) {
        dma.waiting_mode = false;
        dma.due = tick + dma_words(i);
      }
    }
  return status;
}

bool IopHardware::configure_slice(std::uint32_t channel, std::uint32_t address,
                                  std::uint32_t words, std::uint32_t blocks,
                                  std::uint32_t direction) {
  const auto found =
      std::find(dma_channels.begin(), dma_channels.end(), channel);
  if (found == dma_channels.end())
    return false;
  const auto index = std::uint32_t(found - dma_channels.begin());
  address &= 0xffffff;
  const auto bytes = std::uint64_t(words) * blocks * 4;
  if (failed_ || !initialized_ || !words || words > 0xffff || !blocks ||
      blocks > 0xffff || direction > 1 || (address & 3) ||
      address >= 0x200000 || bytes > 0x200000 - address ||
      (index >= 2 && (words > 1024 || bool(direction) != (index == 2))) ||
      (dma_[index].chcr & 0x1000000))
    return false;
  auto &dma = dma_[index];
  dma = {};
  dma.madr = address;
  dma.bcr = words | (blocks << 16);
  dma.chcr = 0x200 | direction | (direction ? 0 : 0x40000000);
  return true; // Configuration does not publish a DMA completion.
}
std::uint32_t IopHardware::start_dma(std::uint32_t channel,
                                     std::uint64_t tick) {
  const auto found =
      std::find(dma_channels.begin(), dma_channels.end(), channel);
  if (found == dma_channels.end())
    return unsupported;
  const auto index = std::uint32_t(found - dma_channels.begin());
  return write(dma_bases[index] + 8, 4, dma_[index].chcr | 0x1000000, tick);
}
std::uint32_t IopHardware::dma_words(std::uint32_t channel) const {
  const auto &dma = dma_[channel];
  const auto count = std::min(dma.remaining, 1024u);
  return channel < 2 ? count : (count / dma.block_words) * dma.block_words;
}
std::uint64_t IopHardware::dma_deadline() const {
  std::uint64_t due{};
  for (std::uint32_t core = 0; core < 4; ++core) {
    const auto &dma = dma_[core];
    if ((dma.chcr & 0x1000000) && !dma.waiting_mode &&
        (dma_configuration[dma_channels[core]] & 8) && dma.due &&
        (!due || dma.due < due))
      due = dma.due;
  }
  return due;
}
std::uint64_t IopHardware::next_event() const {
  const auto dma = dma_deadline();
  const auto sound =
      sound_active_ && sound_tick_ <= UINT64_MAX - 196608
          ? sound_tick_ + ((sound_irq_enabled_[0] || sound_irq_enabled_[1])
                               ? 768
                               : 196608)
          : 0;
  return !dma ? sound : !sound ? dma : std::min(dma, sound);
}
std::uint32_t IopHardware::advance_sound(std::uint64_t tick) {
  if (!sound_active_)
    return 0;
  if (tick < sound_tick_)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  while (tick - sound_tick_ >= 768) {
    const auto frames = std::min<std::uint64_t>(
        (tick - sound_tick_) / 768,
        (sound_irq_enabled_[0] || sound_irq_enabled_[1]) ? 1 : 256);
    audio_profile_.add(profiling::RuntimeMetric::audio_render_calls);
    audio_profile_.add(profiling::RuntimeMetric::audio_generated_frames,
                       frames);
    std::array<std::int16_t, 512> pcm{};
    sound_.render(std::span(pcm).first(frames * 2));
    for (unsigned i = 0; i < frames * 2; ++i) {
      pcm_pending_[pcm_at_++] = pcm[i];
      if (pcm_at_ == pcm_pending_.size()) {
        if (audio_) {
          const auto metric =
              audio_->push(pcm_pending_)
                  ? profiling::RuntimeMetric::audio_output_blocks
                  : profiling::RuntimeMetric::audio_dropped_blocks;
          audio_profile_.add(metric);
        }
        pcm_at_ = 0;
      }
    }
    sound_irq_ = sound_.irq_mask();
    for (unsigned core = 0; core < 2; ++core)
      if (dma_[core].waiting_mode) {
        dma_[core].waiting_mode = false;
        dma_[core].due = sound_tick_ + frames * 768;
      }
    sound_tick_ += frames * 768;
  }
  return 0;
}
std::uint32_t IopHardware::advance_dma(std::uint64_t tick,
                                       std::span<std::byte> ram) {
  if (failed_)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  if (auto status = advance_sound(tick))
    return status;
  for (std::uint32_t core = 0; core < 4; ++core) {
    auto &dma = dma_[core];
    if (!(dma.chcr & 0x1000000) || dma.waiting_mode ||
        !(dma_configuration[dma_channels[core]] & 8))
      continue;
    if (!dma.due) {
      if (tick > UINT64_MAX - 1024)
        return REEMOTION_RUNTIME_HOST_FAILURE;
      dma.due = tick + dma_words(core);
    }
    if (dma.due > tick)
      continue;
    const auto count = dma_words(core) * 4;
    const auto address = dma.madr & 0x1fffffff;
    if (address > ram.size() || count > ram.size() - address)
      return REEMOTION_RUNTIME_HOST_FAILURE;
    std::uint32_t consumed{};
    const auto status = core < 2
                            ? sound_.dma(core, dma.chcr & 1,
                                         ram.subspan(address, count), consumed)
                            : sio2_.dma(core == 2, ram.subspan(address, count),
                                        dma.block_words * 4, consumed);
    if (status)
      return status;
    if (consumed > count || consumed % 4)
      return REEMOTION_RUNTIME_HOST_FAILURE;
    if (!consumed) {
      dma.waiting_mode = true;
      dma.due = 0;
      continue;
    }
    const auto words = consumed / 4;
    dma.madr += consumed;
    dma.remaining -= words;
    const auto blocks = (dma.partial + words) / dma.block_words;
    dma.partial = (dma.partial + words) % dma.block_words;
    dma.bcr -= blocks << 16;
    if (!dma.remaining) {
      dma.chcr &= ~0x1000000u;
      dma.due = 0;
      dicr_[dma_banks[core]] |= 1u << (24 + dma_bits[core]);
    } else {
      if (tick > UINT64_MAX - 1024)
        return REEMOTION_RUNTIME_HOST_FAILURE;
      dma.due = tick + dma_words(core);
    }
    if (core >= 2) {
      auto &other = dma_[core ^ 1];
      if (other.waiting_mode) {
        if (tick > UINT64_MAX - 1024)
          return REEMOTION_RUNTIME_HOST_FAILURE;
        other.waiting_mode = false;
        other.due = tick + dma_words(core ^ 1);
      }
    }
  }
  return 0;
}
std::uint64_t IopHardware::dma_interrupts() const {
  std::uint64_t pending{};
  for (std::uint32_t i = 0; i < 4; ++i) {
    const auto value = dicr_[dma_banks[i]], bit = dma_bits[i];
    if ((value & (1u << (24 + bit))) && (value & (1u << (16 + bit))) &&
        (value & 0x800000))
      pending |= UINT64_C(1) << dma_lines[i];
  }
  return pending;
}
bool IopHardware::dma_irq() const {
  for (std::uint32_t core = 0; core < 2; ++core) {
    const auto value = dicr_[core];
    if ((value & 0x8000) ||
        ((value & 0x800000) &&
         ((value >> 24) & (value >> 16) & (core ? 0x3fu : 0x7fu))))
      return true;
  }
  return false;
}
void IopHardware::enable_dma_interrupt(std::uint32_t line, bool enabled) {
  for (std::uint32_t i = 0; i < 4; ++i)
    if (dma_lines[i] == line) {
      if (enabled)
        dicr_[dma_banks[i]] |= (1u << (16 + dma_bits[i])) | 0x800000;
      else
        dicr_[dma_banks[i]] &= ~(1u << (16 + dma_bits[i]));
    }
}
void IopHardware::acknowledge_dma_interrupt(std::uint32_t line) {
  for (std::uint32_t i = 0; i < 4; ++i)
    if (dma_lines[i] == line)
      dicr_[dma_banks[i]] &= ~(1u << (24 + dma_bits[i]));
}
} // namespace reemotion::runtime
