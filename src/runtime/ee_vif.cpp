#include "reemotion/runtime/ee_vif.hpp"
#include <algorithm>

namespace reemotion::runtime {
namespace {
constexpr auto unsupported = REEMOTION_RUNTIME_UNSUPPORTED;
constexpr auto host_failure = REEMOTION_RUNTIME_HOST_FAILURE;
std::uint32_t read_le(std::span<const std::byte> bytes) {
  std::uint32_t value = 0;
  for (std::uint32_t i = 0; i < bytes.size(); ++i)
    value |= std::uint32_t(std::to_integer<std::uint8_t>(bytes[i])) << (i * 8);
  return value;
}
void store_le(std::span<std::uint8_t> bytes, std::uint32_t value) {
  for (std::uint32_t i = 0; i < 4; ++i)
    bytes[i] = static_cast<std::uint8_t>(value >> (i * 8));
}
} // namespace

bool EeVif::bind(std::span<std::uint8_t> micro, std::span<std::uint8_t> data,
                 VifExecutionPort execution) {
  const auto bytes = unit_ ? vu1_memory_bytes : vu0_memory_bytes;
  if (unit_ > 1 || micro.size() != bytes || data.size() != bytes)
    return false;
  micro_ = micro;
  data_ = data;
  execution_ = execution;
  return true;
}
void EeVif::reset() {
  // Interface reset discards partial commands, never VU code/data or its CPU.
  // ROW/COL and configuration registers survive (Play! and PCSX2). Reset
  // status/command/FIFO state only; this profile also clears ERR like PCSX2.
  discard_input();
  code_ = error_mask_ = 0;
  destination_ = 0;
  marked_ = dbf_ = interrupt_ = irq_stall_ = reverse_ = false;
}
void EeVif::discard_input() {
  pending_.fill({});
  fifo_.fill({});
  pending_size_ = payload_bytes_ = padding_ = remaining_ = fifo_size_ = 0;
  input_bytes_ = cycle_position_ = 0;
  needed_ = 4;
  payload_ = irq_after_ = failed_ = gif_stall_ = false;
}
void EeVif::finish_command() {
  payload_ = false;
  needed_ = 4;
  remaining_ = 0;
  padding_ = (0u - payload_bytes_) & 3;
}
bool EeVif::filling() const {
  const auto cmd = (code_ >> 24) & 0x7f;
  const auto cl = cycle_ & 255, wl = cycle_ >> 8 ? cycle_ >> 8 : 256;
  return payload_ && cmd >= 0x60 && cl < wl && cycle_position_ >= cl;
}
void EeVif::prepare_element() {
  if (filling()) {
    needed_ = 0;
    return;
  }
  needed_ = input_bytes_;
  if (((code_ >> 26) & 3) != 2)
    return;
  const auto cl = cycle_ & 255, wl = cycle_ >> 8 ? cycle_ >> 8 : 256;
  const bool more_input = cl >= wl
                              ? remaining_ > 1
                              : (remaining_ > 1 && cycle_position_ + 1 < cl) ||
                                    (cl && remaining_ > wl - cycle_position_);
  // V3 consumes three components. Observe the next input's first component
  // when one exists, retaining it for that input; the final undefined W is
  // deterministically zero without reading beyond the command payload.
  if (more_input)
    needed_ += input_bytes_ / 3;
}
void EeVif::complete_irq() {
  if (!irq_after_)
    return;
  irq_after_ = false;
  interrupt_ = true;
  if (((code_ >> 24) & 0x7f) != 7)
    irq_stall_ = true;
}
std::uint32_t EeVif::command() {
  code_ = read_le(std::span(pending_).first(4));
  const auto cmd = (code_ >> 24) & 0x7f;
  const auto imm = code_ & 0xffff;
  const auto num = (code_ >> 16) & 255;
  payload_bytes_ = cycle_position_ = 0;
  irq_after_ = (code_ & 0x80000000u) && !(error_mask_ & 1);
  if (cmd >= 0x60) {
    const auto vn = (cmd >> 2) & 3, vl = cmd & 3;
    if (data_.empty() || (vl == 3 && vn != 3))
      return unsupported;
    input_bytes_ = vl == 3 ? 2 : (vn + 1) * (4u >> vl);
    remaining_ = num ? num : 256;
    destination_ = (imm & 0x3ff) + (unit_ && (imm & 0x8000) ? tops_ : 0);
    payload_ = true;
    prepare_element();
    return 0;
  }
  switch (cmd) {
  case 0x00:
    return 0;
  case 0x01:
    cycle_ = imm;
    return 0;
  case 0x02:
    if (!unit_)
      return unsupported;
    offset_ = imm & 0x3ff;
    dbf_ = false;
    tops_ = base_;
    return 0;
  case 0x03:
    if (!unit_)
      return unsupported;
    base_ = imm & 0x3ff;
    return 0;
  case 0x04:
    itops_ = imm & 0x3ff;
    return 0;
  case 0x05:
    mode_ = imm & 3;
    return 0;
  case 0x06:
    return unit_ && execution_.gif
               ? execution_.gif(execution_.owner, GifOperation::mask3,
                                (imm >> 15) & 1, {})
               : unsupported;
  case 0x07:
    mark_ = imm;
    marked_ = true;
    return 0;
  case 0x10:
    return 0; // The busy gate admits this only after the preceding VU
              // completes.
  case 0x11:
  case 0x13:
    return unit_ && execution_.wait_gif
               ? execution_.wait_gif(execution_.owner, cmd == 0x13)
               : unsupported;
  case 0x14:
  case 0x15:
  case 0x17: {
    if (!execution_.start)
      return unsupported;
    if (cmd == 0x15 && unit_) {
      if (!execution_.wait_gif)
        return unsupported;
      if (const auto status = execution_.wait_gif(execution_.owner, false))
        return status;
    }
    // Successful admission captures TOP/ITOP and advances the next buffer.
    const auto old_itop = itop_, old_top = top_;
    // VU XTOP/XITOP observe the invocation's registers, not the preceding
    // invocation or the next double buffer. Publish before entering the VU.
    itop_ = itops_;
    if (unit_)
      top_ = tops_;
    const auto status =
        execution_.start(execution_.owner, imm * 8, cmd == 0x17);
    if (status) {
      if (status == unsupported) {
        // Only an unstarted rejection permits rollback. A terminal provider
        // failure can retain earlier VU effects and its invocation controls.
        itop_ = old_itop;
        top_ = old_top;
      }
      return status;
    }
    if (unit_) {
      dbf_ = !dbf_;
      tops_ = (base_ + (dbf_ ? offset_ : 0)) & 0x3ff;
    }
    return 0;
  }
  case 0x20:
    needed_ = 4;
    remaining_ = 1;
    break;
  case 0x30:
  case 0x31:
    needed_ = 16;
    remaining_ = 1;
    break;
  case 0x50:
  case 0x51:
    if (!unit_ || !execution_.gif)
      return unsupported;
    needed_ = 16;
    remaining_ = imm ? imm : 65536;
    break;
  case 0x4a:
    if (micro_.empty())
      return unsupported;
    needed_ = 8;
    remaining_ = num ? num : 256;
    destination_ = imm * 8;
    break;
  default:
    return unsupported;
  }
  payload_ = true;
  input_bytes_ = needed_;
  return 0;
}
std::uint32_t EeVif::commit_payload() {
  const auto cmd = (code_ >> 24) & 0x7f;
  const auto bytes = std::span(pending_).first(needed_);
  const bool fill = filling();
  const auto consumed = fill ? 0 : input_bytes_;
  if (cmd == 0x50 || cmd == 0x51) {
    const auto status = execution_.gif(
        execution_.owner,
        cmd == 0x50 ? GifOperation::path2 : GifOperation::direct_hl, 0, bytes);
    if (status)
      return status;
  } else if (cmd == 0x4a) {
    // Both VU memories wrap at their own physical capacity.
    for (std::uint32_t i = 0; i < 8; ++i)
      micro_[(destination_ + i) & (micro_.size() - 1)] =
          std::to_integer<std::uint8_t>(bytes[i]);
    destination_ += 8;
  } else if (cmd == 0x20) {
    mask_ = read_le(bytes);
  } else if (cmd == 0x30 || cmd == 0x31) {
    auto &bank = cmd == 0x30 ? row_ : col_;
    for (std::uint32_t i = 0; i < 4; ++i)
      bank[i] = read_le(bytes.subspan(i * 4, 4));
  } else {
    const auto vn = (cmd >> 2) & 3, vl = cmd & 3;
    std::array<std::uint32_t, 4> value{};
    if (fill) {
      // No source is consumed in filling slots. MASK selects ROW/COL or
      // protection; an unmasked source-less DATA component is defined as zero
      // in this functional profile, as in Play!, not as host stale bytes.
    } else if (vl == 3) {
      const auto packed = read_le(bytes);
      for (std::uint32_t i = 0; i < 3; ++i)
        value[i] = ((packed >> (i * 5)) & 31) << 3;
      value[3] = (packed >> 15) << 7;
    } else {
      const auto width = 4u >> vl;
      for (std::uint32_t i = 0; i <= vn; ++i) {
        auto bits = read_le(bytes.subspan(i * width, width));
        if (width != 4 && !(code_ & 0x4000) && (bits & (1u << (width * 8 - 1))))
          bits |= UINT32_MAX << (width * 8);
        value[i] = bits;
      }
      if (vn == 2 && needed_ > input_bytes_) {
        auto bits = read_le(bytes.subspan(input_bytes_, width));
        if (width != 4 && !(code_ & 0x4000) && (bits & (1u << (width * 8 - 1))))
          bits |= UINT32_MAX << (width * 8);
        value[3] = bits;
      }
      // Scalar is broadcast; the V2 high pair follows the observed console
      // replication also used by PCSX2, rather than host uninitialized data.
      if (!vn)
        value.fill(value[0]);
      else if (vn == 1) {
        value[2] = value[0];
        value[3] = value[1];
      }
    }
    const auto column = std::min(cycle_position_, 3u);
    const auto address = (destination_ * 16) & (data_.size() - 1);
    for (std::uint32_t i = 0; i < 4; ++i) {
      const auto selector =
          (cmd & 0x10) ? (mask_ >> (column * 8 + i * 2)) & 3 : 0;
      if (selector == 3)
        continue;
      auto bits = value[i];
      if (selector == 1)
        bits = row_[i];
      else if (selector == 2)
        bits = col_[column];
      else if (vl != 3) {
        if (mode_ == 1 || mode_ == 2)
          bits += row_[i];
        if (mode_ == 2 || mode_ == 3)
          row_[i] = bits;
      }
      store_le(data_.subspan(address + i * 4, 4), bits);
    }
    ++destination_;
    const auto wl = cycle_ >> 8 ? cycle_ >> 8 : 256;
    if (++cycle_position_ == wl) {
      if ((cycle_ & 255) >= wl)
        destination_ += (cycle_ & 255) - wl;
      cycle_position_ = 0;
    }
  }
  payload_bytes_ += consumed;
  if (!--remaining_)
    finish_command();
  else if (cmd >= 0x60)
    prepare_element();
  return 0;
}
VifProgress EeVif::consume(std::span<const std::byte> bytes) {
  if (reverse_)
    return {unsupported, 0, false};
  const auto initial = bytes.size();
  auto result = [&](std::uint32_t status) {
    return VifProgress{
        status, static_cast<std::uint32_t>(initial - bytes.size()), irq_stall_};
  };
  if (failed_)
    return result(host_failure);
  while (!bytes.empty() || (payload_ && !needed_) || pending_size_ >= needed_) {
    // In the worker profile VIF1 and VU1 share one owner. Preserve the input
    // suffix until the asynchronous start completes; VIF0 remains synchronous.
    if (unit_ && execution_.busy && execution_.busy(execution_.owner))
      break;
    if (padding_) {
      const auto count = std::min<std::size_t>(padding_, bytes.size());
      bytes = bytes.subspan(count);
      padding_ -= count;
      continue;
    }
    if (irq_stall_) {
      // MARK can pass a command-IRQ stall, without clearing the interrupt.
      // DMA input is word-framed; fragmented CPU FIFO writes are coalesced by
      // feed() before this inspection.
      if (bytes.size() < 4 || ((read_le(bytes.first(4)) >> 24) & 0x7f) != 7)
        break;
    }
    // A V3 lookahead can already occupy pending_ during a source-free fill.
    // Keep that component for the next real input instead of subtracting it
    // from a zero-byte requirement or consuming new stream bytes.
    if (pending_size_ < needed_) {
      const auto count =
          std::min<std::size_t>(needed_ - pending_size_, bytes.size());
      std::copy_n(bytes.begin(), count, pending_.begin() + pending_size_);
      bytes = bytes.subspan(count);
      pending_size_ += count;
    }
    if (pending_size_ < needed_)
      continue;
    const auto consumed = payload_ ? (filling() ? 0 : input_bytes_) : 4;
    const auto status = payload_ ? commit_payload() : command();
    gif_stall_ = status == 5;
    if (gif_stall_)
      return result(0);
    // V3 lookahead belongs to the next element, not the current consumption.
    if (consumed && pending_size_ > consumed)
      std::move(pending_.begin() + consumed, pending_.begin() + pending_size_,
                pending_.begin());
    pending_size_ -= consumed;
    if (status) {
      failed_ = true;
      return result(host_failure);
    }
    if (!payload_)
      complete_irq();
  }
  return result(0);
}
std::uint32_t EeVif::feed(std::span<const std::byte> bytes) {
  const auto capacity = unit_ ? 256u : 128u;
  if (fifo_size_) {
    if (bytes.size() > capacity - fifo_size_)
      return unsupported;
    std::copy(bytes.begin(), bytes.end(), fifo_.begin() + fifo_size_);
    fifo_size_ += bytes.size();
    bytes = std::span(fifo_).first(fifo_size_);
  }
  auto progress = consume(bytes);
  if (progress.status)
    return progress.status;
  const auto tail = bytes.subspan(progress.consumed);
  if (tail.size() > capacity) {
    failed_ = true;
    return host_failure;
  }
  if (tail.data() != fifo_.data())
    std::move(tail.begin(), tail.end(), fifo_.begin());
  fifo_size_ = tail.size();
  return 0;
}
std::uint32_t EeVif::read(std::uint32_t reg, std::uint32_t &out) const {
  switch (reg) {
  case 0x00:
    out = (payload_ || pending_size_ || padding_ ? 1u : 0u) |
          (marked_ ? 0x40u : 0u) | (gif_stall_ ? 8u : 0u) |
          (failed_ ? 0x2000u : 0u) | (dbf_ ? 0x80u : 0u) |
          (interrupt_ ? 0x800u : 0u) | (irq_stall_ ? 0x400u : 0u) |
          (reverse_ ? 1u << 23 : 0u) | (((fifo_size_ + 15) / 16) << 24);
    break;
  case 0x10:
    out = 0;
    break;
  case 0x20:
    out = error_mask_;
    break;
  case 0x30:
    out = mark_;
    break;
  case 0x40:
    out = cycle_;
    break;
  case 0x50:
    out = mode_;
    break;
  case 0x60:
    // ROW/COL/MASK also use the private payload counter, but NUM is only
    // the architectural MPG/UNPACK transfer count.
    out = ((code_ >> 24 & 0x7f) == 0x4a || (code_ >> 24 & 0x7f) >= 0x60)
              ? remaining_ & 255
              : 0;
    break;
  case 0x70:
    out = mask_;
    break;
  case 0x80:
    out = code_;
    break;
  case 0x90:
    out = itops_;
    break;
  case 0xa0:
    if (!unit_)
      return unsupported;
    out = base_;
    break;
  case 0xb0:
    if (!unit_)
      return unsupported;
    out = offset_;
    break;
  case 0xc0:
    if (!unit_)
      return unsupported;
    out = tops_;
    break;
  case 0xd0:
    out = itop_;
    break;
  case 0xe0:
    if (!unit_)
      return unsupported;
    out = top_;
    break;
  default:
    if (reg >= 0x100 && reg <= 0x130 && !(reg & 15))
      out = row_[(reg - 0x100) / 16];
    else if (reg >= 0x140 && reg <= 0x170 && !(reg & 15))
      out = col_[(reg - 0x140) / 16];
    else
      return unsupported;
  }
  return 0;
}
std::uint32_t EeVif::write(std::uint32_t reg, std::uint32_t value) {
  if (reg == 0) {
    if (!unit_ || (value & ~(1u << 23)))
      return unsupported;
    const bool reverse = value & (1u << 23);
    if (reverse != reverse_ &&
        (payload_ || pending_size_ || padding_ || fifo_size_))
      return unsupported;
    reverse_ = reverse;
    return 0;
  }
  if (reg == 0x10) {
    if (value & ~9u)
      return unsupported;
    if (value & 1)
      reset();
    if (value & 8) {
      interrupt_ = irq_stall_ = false;
      return feed({});
    }
    return 0;
  }
  if (reg == 0x20) {
    if (value & ~7u)
      return unsupported;
    error_mask_ = value;
    return 0;
  }
  if (reg == 0x30) {
    mark_ = value & 0xffff;
    marked_ = false;
    return 0;
  }
  return unsupported;
}
} // namespace reemotion::runtime
