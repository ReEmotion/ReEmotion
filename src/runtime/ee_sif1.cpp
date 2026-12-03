#include "reemotion/runtime/ee_devices.hpp"
#include <climits>

namespace reemotion::runtime {
namespace {
constexpr std::size_t max_transfer = 32U << 20;
const std::byte *source(const ReEmotionMemoryViewV1 &view,
                        std::uint32_t address, std::uint32_t bytes) {
  const bool spr = address & 0x80000000u;
  const auto offset = spr ? address & 0x3fff : address;
  const auto capacity = spr ? 0x4000u : 0x02000000u;
  const auto *base = spr ? view.scratchpad : view.ram;
  if (!base || (address & 15) || (spr && (address & 0x7fffc000)) ||
      offset > capacity || bytes > capacity - offset)
    return nullptr;
  return reinterpret_cast<const std::byte *>(base + offset);
}
std::uint32_t status(std::uint32_t value) {
  return value == 0 || value == 3 ? value : 4u;
}
} // namespace

std::uint32_t
EeDevices::submit_sif1(std::span<const SifDmaDescriptor> descriptors,
                       std::uint32_t &transaction) {
  if (descriptors.empty() || descriptors.size() > 32 || !sif1_.accept_dma ||
      !dma_enabled() || (channels_[6].chcr & 0x100) ||
      ((pcr_ & 0x80000000) && !(pcr_ & 0x00400000)))
    return 3;
  if (sif_transaction_ == INT32_MAX)
    return 4; // Never reuse a visible ID in this instance.
  std::vector<std::vector<std::byte>> snapshots;
  std::vector<SifTransfer> transfers;
  snapshots.reserve(descriptors.size());
  transfers.reserve(descriptors.size());
  std::size_t total = 0;
  for (const auto &d : descriptors) {
    if (!d.size || d.size > 0xffffu * 16 || (d.destination & 3) ||
        (d.attributes & ~0x46u))
      return 3;
    const auto bytes = (d.size + 15) & ~15u;
    const auto *data = source(*view_, d.source, bytes);
    if (!data || bytes > max_transfer - total)
      return 3;
    total += bytes;
    snapshots.emplace_back(data, data + bytes);
    transfers.push_back(
        {d.destination, d.size, d.attributes, snapshots.back()});
  }
  const auto last = descriptors.back();
  const auto accepted = status(sif1_.accept_dma(sif1_.owner, transfers));
  if (accepted)
    return accepted;
  // Peer acceptance is the effect boundary. No fallible operation follows it.
  channels_[6].madr = last.source + ((last.size + 15) & ~15u);
  channels_[6].qwc = 0;
  channels_[6].chcr &= ~0x100u;
  stat_ |= 1u << 6;
  transaction = ++sif_transaction_;
  return 0;
}

std::uint32_t EeDevices::transfer_sif1(const Channel &requested) {
  if (!sif1_.accept_fifo || !(requested.chcr & 1) ||
      (requested.chcr & 0xfe32u) ||
      ((pcr_ & 0x80000000) && !(pcr_ & 0x00400000)))
    return 3;
  auto c = requested;
  const auto mode = (c.chcr >> 2) & 3;
  if (mode > 1 || (!mode && (c.chcr & 0x40)) || (mode && c.qwc))
    return 3;
  std::vector<std::byte> fifo;
  auto append = [&](std::uint32_t address, std::uint32_t bytes) {
    const auto *data = source(*view_, address, bytes);
    if (!data || bytes > max_transfer - fifo.size())
      return false;
    fifo.insert(fifo.end(), data, data + bytes);
    return true;
  };
  if (!mode) {
    if (!append(c.madr, c.qwc * 16))
      return 3;
    c.madr += c.qwc * 16;
  } else {
    bool finished = false;
    for (unsigned tags = 0; tags < 65536; ++tags) {
      const auto *tag = source(*view_, c.tadr, 16);
      if (!tag)
        return 3;
      auto word = [&](unsigned at) {
        std::uint32_t value = 0;
        for (unsigned j = 0; j < 4; ++j)
          value |= std::uint32_t(tag[at + j]) << (8 * j);
        return value;
      };
      const auto t = word(0), address = word(4), qwc = t & 0xffff;
      const auto id = (t >> 28) & 7;
      // SIF1 has no source-chain return stack. Stall/priority routing is
      // absent.
      if ((t & 0x0c000000) || id == 4 || id == 5 || id == 6)
        return 3;
      if (c.chcr & 0x40) {
        // TTE transfers the upper 64 bits, not the complete EE source tag.
        if (8 > max_transfer - fifo.size())
          return 3;
        fifo.insert(fifo.end(), tag + 8, tag + 16);
      }
      const auto following = c.tadr + 16;
      const auto data = id == 0 || id == 3 ? address : following;
      if (!append(data, qwc * 16))
        return 3;
      c.chcr = (c.chcr & 0xffff) | (t & 0xffff0000);
      c.madr = data + qwc * 16;
      if (id == 0) {
        c.tadr = following;
        finished = true;
      } else if (id == 7)
        finished = true;
      else if (id == 1)
        c.tadr = following + qwc * 16;
      else if (id == 2)
        c.tadr = address;
      else
        c.tadr = following;
      if ((requested.chcr & 0x80) && (t & 0x80000000))
        finished = true;
      if (finished)
        break;
    }
    if (!finished)
      return 3;
  }
  const auto accepted = status(sif1_.accept_fifo(sif1_.owner, fifo));
  if (accepted)
    return accepted;
  c.qwc = 0;
  c.chcr &= ~0x100u;
  channels_[6] = c;
  stat_ |= 1u << 6;
  return 0;
}
} // namespace reemotion::runtime
namespace reemotion::runtime {
Result<std::vector<std::byte>>
EeDevices::capture_sif_source(std::uint32_t address,
                              std::uint32_t bytes) const {
  if (address >= 0x20000000 && address < 0x22000000)
    address -= 0x20000000;
  if (address >= 0x80000000 && address < 0xc0000000)
    address &= 0x1fffffff;
  if (!view_->ram || address > 0x02000000 || bytes > 0x02000000 - address ||
      bytes > 1024 * 1024)
    return failure(Error{std::make_error_code(std::errc::bad_address),
                         "SIF capture is outside bounded EE RAM"});
  const auto *begin = reinterpret_cast<const std::byte *>(view_->ram) + address;
  return std::vector<std::byte>(begin, begin + bytes);
}
} // namespace reemotion::runtime
