#include "reemotion/runtime/ee_devices.hpp"
#include <cstdlib>
#include <cstring>

namespace reemotion::runtime {
std::uint32_t EeDevices::arm_sif0(const Channel &c) {
  // The receive profile accepts complete tags, not a resumed partial payload.
  // Starting an empty peripheral channel leaves STR set until real input ends
  // it.
  const auto control = c.chcr & 0xffff;
  if ((control != 0x104 && control != 0x184) || c.qwc ||
      ((pcr_ & 0x80000000) && !(pcr_ & (1u << 21))))
    return 3;
  channels_[5] = c;
  return 0;
}

std::uint32_t EeDevices::receive_sif0(std::span<const std::byte> input) {
  auto c = channels_[5];
  const auto control = c.chcr & 0xffff;
  if (!dma_enabled() || !(c.chcr & 0x100) ||
      (control != 0x104 && control != 0x184) || c.qwc ||
      ((pcr_ & 0x80000000) && !(pcr_ & (1u << 21))) || input.empty() ||
      input.size() > REEMOTION_STUB_RAM_BYTES || (input.size() & 15) ||
      (view_->protected_count && !view_->protected_ranges))
    return 3;

  struct Copy {
    std::uint8_t *destination;
    std::vector<std::byte> bytes;
  };
  std::vector<Copy> copies;
  auto word = [&](std::size_t at) {
    std::uint32_t value = 0;
    for (unsigned j = 0; j < 4; ++j)
      value |= std::uint32_t(std::to_integer<std::uint8_t>(input[at + j]))
               << (8 * j);
    return value;
  };
  bool completed = false;
  for (std::size_t at = 0; at < input.size();) {
    const auto tag = word(at), address = word(at + 4);
    const auto id = (tag >> 28) & 7;
    const auto bytes = (tag & 0xffff) * 16;
    // Only CNTS/CNT/END are destination tags. Priority/stall modes are not
    // modeled; D_CTRL rejects stall routing before a channel can be armed.
    if ((id != 0 && id != 1 && id != 7) || (tag & 0x0c000000))
      return 3;
    at += 16;
    if (bytes > input.size() - at)
      return 3;
    const bool spr = address & 0x80000000u;
    const auto offset = spr ? address & 0x3fff : address;
    const auto size = spr ? REEMOTION_STUB_SPR_BYTES : REEMOTION_STUB_RAM_BYTES;
    auto *base = spr ? view_->scratchpad : view_->ram;
    if (!base || (address & 15) || (spr && (address & 0x7fffc000)) ||
        offset > size || bytes > size - offset)
      return 3;
    for (unsigned j = 0; bytes && j < view_->protected_count; ++j) {
      const auto &r = view_->protected_ranges[j];
      if (r.bank == (spr ? 2u : 1u) && offset < r.end &&
          r.begin < offset + bytes)
        std::abort(); // Peer DMA obeys the same fatal code-write policy as EE.
    }
    copies.push_back(
        {base + offset, std::vector<std::byte>(input.begin() + at,
                                               input.begin() + at + bytes)});
    c.chcr = (c.chcr & 0xffff) | (tag & 0xffff0000);
    c.madr = address + bytes;
    c.qwc = 0;
    at += bytes;
    completed = id == 7 || ((c.chcr & 0x80) && (tag & 0x80000000));
    if (completed && at != input.size())
      return 3;
  }
  // Snapshot every payload before writes, including when input aliases RAM.
  // No guest callback runs here; the pending channel bit follows committed
  // data.
  for (const auto &copy : copies)
    if (!copy.bytes.empty())
      std::memcpy(copy.destination, copy.bytes.data(), copy.bytes.size());
  if (completed)
    c.chcr &= ~0x100u;
  channels_[5] = c;
  if (completed)
    stat_ |= 1u << 5;
  return 0;
}
} // namespace reemotion::runtime
