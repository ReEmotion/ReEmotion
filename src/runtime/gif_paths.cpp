#include "reemotion/runtime/gif_paths.hpp"
#include <algorithm>

namespace reemotion::runtime {
namespace {
std::uint64_t word(std::span<const std::byte> bytes) {
  std::uint64_t value{};
  for (std::uint32_t i = 0; i < 8; ++i)
    value |= std::uint64_t(std::to_integer<std::uint8_t>(bytes[i])) << (8 * i);
  return value;
}
} // namespace
void GifPaths::reset_streams() noexcept {
  paths_ = {};
  active_ = 0;
  interrupted_ = reverse_ = failed_ = false;
}
void GifPaths::reset() noexcept {
  // BUSDIR belongs to GS. Resetting the GIF decoder does not write it.
  const auto direction = reverse_;
  reset_streams();
  reverse_ = direction;
  mode_ = control_ = 0;
  mask3_ = false;
}
bool GifPaths::pending() const noexcept {
  return std::any_of(paths_.begin(), paths_.end(),
                     [](const Path &p) { return p.packet || p.queued; });
}
GifProgress GifPaths::transfer(GifOperation operation, std::uint32_t value,
                               std::span<const std::byte> bytes) {
  if (failed_)
    return {4};
  if (operation == GifOperation::mask3) {
    if (value > 1 || !bytes.empty())
      return {3};
    mask3_ = value;
    return {0, 0, true};
  }
  if (operation == GifOperation::wait12 ||
      operation == GifOperation::wait_all) {
    if (!bytes.empty())
      return {3};
    const auto count = operation == GifOperation::wait12 ? 2 : 3;
    for (int i = 0; i < count; ++i)
      if (paths_[i].packet || paths_[i].queued)
        return {};
    return {0, 0, true};
  }
  if (operation == GifOperation::path1)
    return consume(1, bytes);
  if (operation == GifOperation::path2 || operation == GifOperation::direct_hl)
    return consume(2, bytes, operation == GifOperation::direct_hl);
  return {3};
}
GifProgress GifPaths::consume(std::uint32_t path,
                              std::span<const std::byte> bytes, bool hl) {
  if (path < 1 || path > 3 || bytes.size() % 16)
    return {3};
  if (failed_)
    return {4};
  auto &p = paths_[path - 1];
  std::uint32_t consumed{};
  p.queued = !bytes.empty();
  while (!bytes.empty()) {
    if ((control_ & 8) || reverse_)
      break;
    if (active_ != path && path > 1 && paths_[0].queued)
      break;
    if (active_ && active_ != path) {
      const auto &three = paths_[2];
      if (active_ != 3 || path == 3 || hl || !(mode_ & 4) || three.flag < 2 ||
          !three.remaining)
        break;
      interrupted_ = true;
      active_ = path;
    }
    if (!active_) {
      if (path == 3 && !p.packet && (mask3_ || (mode_ & 1)))
        break;
      if (path > 1 && paths_[0].queued)
        break;
      if (path == 3 && paths_[1].queued)
        break;
      active_ = path;
    }
    const bool tag = !p.remaining;
    const auto qwords =
        tag ? 1u : std::min<std::uint32_t>(p.remaining, bytes.size() / 16);
    const auto part = bytes.first(qwords * 16);
    if (!send_ || !send_(owner_, path, part)) {
      failed_ = true;
      return {4, consumed};
    }
    if (tag) {
      const auto lo = word(part);
      const auto loops = std::uint32_t(lo & 0x7fff);
      const auto regs = std::uint32_t(lo >> 60) ? std::uint32_t(lo >> 60) : 16;
      p.flag = (lo >> 58) & 3;
      p.remaining = p.flag == 0   ? loops * regs
                    : p.flag == 1 ? (loops * regs + 1) / 2
                                  : loops;
      p.eop = lo & 0x8000;
      p.packet = true;
    } else
      p.remaining -= qwords;
    bytes = bytes.subspan(part.size());
    consumed += part.size();
    if (!p.remaining && p.eop) {
      p.packet = false;
      active_ = interrupted_ && path != 3 ? 3 : 0;
      if (path != 3)
        interrupted_ = false;
      // Re-arbitrate at every packet boundary, including a masked PATH3 tail.
    }
  }
  p.queued = !bytes.empty();
  return {0, consumed, bytes.empty()};
}
std::uint32_t GifPaths::write(std::uint32_t address, std::uint32_t value) {
  if (address == 0x10003000) {
    if (value & ~9u)
      return 3;
    if (value & 1)
      reset();
    control_ = value & 8;
    return 0;
  }
  if (address == 0x10003010) {
    if (value & ~5u)
      return 3;
    mode_ = value;
    return 0;
  }
  return 3;
}
std::uint32_t GifPaths::read(std::uint32_t address,
                             std::uint32_t &value) const {
  if (address == 0x10003000)
    value = control_;
  else if (address == 0x10003010)
    value = mode_;
  else if (address == 0x10003020) {
    value = (mode_ & 5) | (mask3_ ? 2u : 0u) | (control_ & 8) |
            (interrupted_ ? 0x20u : 0u) | (paths_[2].queued ? 0x40u : 0u) |
            (paths_[1].queued ? 0x80u : 0u) | (paths_[0].queued ? 0x100u : 0u) |
            (active_ ? 0x200u : 0u) | (active_ << 10) |
            (reverse_ ? 0x1000u : 0u);
  } else
    return 3;
  return 0;
}
} // namespace reemotion::runtime
