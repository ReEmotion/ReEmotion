#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace reemotion::runtime {
namespace {
constexpr std::array<std::uint32_t, 10> bases{
    0x10008000, 0x10009000, 0x1000a000, 0x1000b000, 0x1000b400,
    0x1000c000, 0x1000c400, 0x1000c800, 0x1000d000, 0x1000d400};
constexpr std::uint32_t max_transfer = 32 * 1024 * 1024;
struct Copy {
  std::uint8_t *destination;
  std::vector<std::byte> bytes;
};
} // namespace
EeDevices::EeDevices(ReEmotionMemoryViewV1 &view, GifReceiver gif,
                     std::uint32_t n, std::uint32_t d, EeHsyncClock hsync)
    : view_(&view), gif_(gif), timers_(hsync), refresh_num_(n),
      refresh_den_(d) {
  gif_paths_.bind(
      this, [](void *p, std::uint32_t path, std::span<const std::byte> bytes) {
        auto &s = *static_cast<EeDevices *>(p);
        return s.graphics_.gif_path
                   ? s.graphics_.gif_path(s.graphics_.owner, path, bytes)
                   : s.gif_.accept && s.gif_.accept(s.gif_.owner, bytes);
      });
}
bool EeDevices::dma_condition() const noexcept {
  return ((stat_ | ~pcr_) & 0x3ff) == 0x3ff;
}
std::uint32_t EeDevices::interrupt_lines() const noexcept {
  return ((intc_stat_ & intc_mask_) ? 0x400u : 0) |
         ((((stat_ & (stat_ >> 16)) & 0x63ff) || (stat_ & 0x8000)) ? 0x800u
                                                                   : 0);
}
std::uint32_t EeDevices::read(std::uint64_t a, std::uint32_t w,
                              unsigned __int128 &out) {
  // VSync polling already synchronized this read. Avoid walking unrelated
  // device ranges for the common, side-effect-free B32 INTC status register.
  if (a == 0x1000f000 && w == 4) {
    out = intc_stat_;
    return 0;
  }
  if (a >= 0x10002000 && a < 0x10002040) {
    if (!ipu_)
      return 3;
    if (pump_ipu())
      return 4;
    return ipu_->read(a, w, out);
  }
  if (a == 0x10007000 && w == 16) {
    if (!ipu_)
      return 3;
    if (pump_ipu())
      return 4;
    if (ipu_->output_size() < 16)
      return 3;
    ipu_->output({reinterpret_cast<std::byte *>(&out), 16});
    return pump_ipu();
  }
  if (a >= 0x10003000 && a < 0x10003030) {
    if ((w != 4 && w != 8) || (a & (w - 1)) || (a & 8))
      return 3;
    const auto base = static_cast<std::uint32_t>(a) & ~15u;
    std::uint32_t value{};
    const auto status = gif_paths_.read(base, value);
    if (!status) {
      if (base == 0x10003020)
        value |= (gif_fifo_size_ / 16) << 24;
      out = (w == 4 && (a & 4)) ? 0 : value;
    }
    return status;
  }
  if (graphics_.read && ((a >= 0x12000000 && a < 0x12002000) ||
                         (a >= 0x10003000 && a < 0x10003030))) {
    std::uint64_t value{};
    const auto status = graphics_.read(graphics_.owner, a, w, value);
    if (!status)
      out = value;
    return status;
  }
  if (a >= 0x10005000 && a < 0x10006000) {
    const bool reverse =
        vif1_.owner
            ? (vif1_.observation(vif1_.owner).registers[0] & (1u << 23)) != 0
            : vif_[1].reverse();
    if ((w != 4 && w != 8 && w != 16) || (a & (w - 1)) || !reverse ||
        !graphics_.read_fifo)
      return 3;
    std::array<std::byte, 16> bytes{};
    std::uint32_t available{};
    const auto status = graphics_.read_fifo(
        graphics_.owner, std::span(bytes).first(w), available);
    if (status)
      return status;
    out = 0;
    for (unsigned i = 0; i < w; ++i)
      out |= static_cast<unsigned __int128>(std::to_integer<unsigned>(bytes[i]))
             << (i * 8);
    return 0;
  }
  if (w != 4 || (a & 3))
    return 3;
  for (std::uint32_t unit = 0; unit < 2; ++unit) {
    const auto base = 0x10003800u + unit * 0x400;
    if (a >= base && a < base + 0x180) {
      std::uint32_t value{};
      const auto status = unit == 1 && vif1_.owner
                              ? vif1_.read(vif1_.owner, a - base, value)
                              : vif_[unit].read(a - base, value);
      if (!status && unit == 1 && a == base && (value & (1u << 23)) &&
          graphics_.read_fifo) {
        std::uint32_t available{};
        const auto result = graphics_.read_fifo(graphics_.owner, {}, available);
        if (result)
          return result;
        value = (value & ~(31u << 24)) |
                (std::min(16u, (available + 15) / 16) << 24);
      }
      if (!status)
        out = value;
      return status;
    }
  }
  std::uint32_t v;
  if (a >= 0x10000000 && a < 0x10002000) {
    const auto status = timers_.read(a, v);
    if (status)
      return status;
  } else if (a == 0x1000e000)
    v = ctrl_;
  else if (a == 0x1000f520 || a == 0x1000f590)
    v = enable_;
  else if (a == 0x1000e010)
    v = stat_;
  else if (a == 0x1000e020)
    v = pcr_;
  else if (a == 0x1000e060)
    v = stadr_;
  else if (a == 0x1000e030 || a == 0x1000e040 || a == 0x1000e050)
    v = 0; // Disabled interleave/MFIFO configuration in this profile.
  else if (a == 0x1000f010)
    v = intc_mask_;
  else if (a >= 0x1000f200 && a < 0x1000f240 && !(a & 15)) {
    const auto id = (a - 0x1000f200) / 16 + 1;
    const auto status = sif_.read(id, v);
    if (status)
      return status;
  } else {
    bool found = false;
    for (unsigned i = 0; i < bases.size(); ++i) {
      if (a < bases[i] || a >= bases[i] + 0x90)
        continue;
      const auto &c = channels_[i];
      switch (a - bases[i]) {
      case 0:
        v = c.chcr;
        break;
      case 0x10:
        v = c.madr;
        break;
      case 0x20:
        v = c.qwc;
        break;
      case 0x30:
        v = c.tadr;
        break;
      case 0x40:
        v = c.asr0;
        break;
      case 0x50:
        v = c.asr1;
        break;
      case 0x80:
        v = c.sadr;
        break;
      default:
        return 3;
      }
      found = true;
      break;
    }
    if (!found)
      return 3;
  }
  out = v;
  return 0;
}
std::uint32_t EeDevices::write(std::uint64_t a, std::uint32_t w,
                               std::uint64_t lo, std::uint64_t hi) {
  intc_observation_valid_ = false;
  if ((a >= 0x10002000 && a < 0x10002040) || a == 0x10007010) {
    if (!ipu_)
      return 3;
    if (const auto status = pump_ipu())
      return status;
    if (const auto status = ipu_->write(a, w, lo, hi))
      return status;
    if (ipu_->take_interrupt())
      intc_stat_ |= 1u << 8;
    request_ipu_service();
    return 0;
  }
  for (std::uint32_t unit = 0; unit < 2; ++unit) {
    const auto fifo = 0x10004000u + unit * 0x1000;
    if (a >= fifo && a < fifo + 0x1000) {
      if ((w != 4 && w != 8 && w != 16) || (a & (w - 1)) ||
          w > fifo + 0x1000 - a)
        return 3;
      if (vif_dma_[unit])
        return 3; // CPU writes cannot overtake a retained DMA suffix.
      std::array<std::byte, 16> bytes{};
      for (std::uint32_t i = 0; i < w; ++i)
        bytes[i] =
            std::byte((i < 8 ? lo >> (i * 8) : hi >> ((i - 8) * 8)) & 255);
      if (unit == 1 && vif1_.owner) {
        std::uint64_t sequence{};
        return vif1_.input(vif1_.owner, std::span(bytes).first(w), true, cost_,
                           sequence);
      }
      const auto status = vif_[unit].feed(std::span(bytes).first(w));
      if (vif_[unit].interrupt())
        intc_stat_ |= 1u << (4 + unit);
      return status;
    }
    const auto base = 0x10003800u + unit * 0x400;
    if (a >= base && a < base + 0x180) {
      if (w != 4 || (a & 3))
        return 3;
      if (a == base && vif_dma_[unit])
        return 3;
      if (unit == 1 && vif1_.owner) {
        const auto status =
            vif1_.write(vif1_.owner, a - base, static_cast<std::uint32_t>(lo));
        if (status)
          return status;
        if (a == base + 0x10 && (lo & 1)) {
          vif_dma_[1].reset();
          channels_[1].chcr &= ~0x100u;
        }
        return advance_vif1() ? 0 : 4;
      }
      const auto status =
          vif_[unit].write(a - base, static_cast<std::uint32_t>(lo));
      if (status)
        return status;
      if (vif_[unit].interrupt())
        intc_stat_ |= 1u << (4 + unit);
      if (dma_enabled())
        return pump_vif(unit);
      return 0;
    }
  }
  if (a >= 0x10003000 && a < 0x10003030) {
    if (w != 4 || (a & 3))
      return 3;
    const auto status = gif_paths_.write(a, static_cast<std::uint32_t>(lo));
    if (status)
      return status;
    if (a == 0x10003000 && (lo & 1)) {
      gif_fifo_begin_ = gif_fifo_size_ = 0;
      if (graphics_.reset_gif && !graphics_.reset_gif(graphics_.owner))
        return 4;
    }
    return pump_gif() ? 0 : 4;
  }
  if (a == 0x10006000) {
    if (w != 16)
      return 3;
    if (!pump_gif())
      return 4;
    if (gif_fifo_size_ == gif_fifo_.size())
      return 3;
    for (std::uint32_t i = 0; i < 16; ++i)
      gif_fifo_[(gif_fifo_begin_ + gif_fifo_size_ + i) % gif_fifo_.size()] =
          std::byte((i < 8 ? lo >> (8 * i) : hi >> (8 * (i - 8))) & 255);
    gif_fifo_size_ += 16;
    return pump_gif() ? 0 : 4;
  }
  if (graphics_.write &&
      ((a >= 0x12000000 && a < 0x12002000) ||
       (a >= 0x10003000 && a < 0x10003030) || a == 0x10006000)) {
    const auto status = graphics_.write(graphics_.owner, a, w, lo, hi);
    if (!status && a == 0x12001000 && (w == 4 || w == 8) && (lo & 0x200)) {
      smode1_ = 0;
      gif_paths_.reset_streams();
    }
    if (!status && a == 0x12001040)
      gif_paths_.reverse(lo & 1);
    if (!status && (a == 0x12000010 || a == 0x12000014) &&
        (w == 4 || (w == 8 && a == 0x12000010))) {
      const unsigned shift = (a & 4) * 8;
      smode1_ = w == 8 ? lo
                       : (smode1_ & ~(0xffffffffULL << shift)) |
                             ((lo & 0xffffffff) << shift);
      const unsigned cmod = (smode1_ >> 13) & 3;
      // Only explicit NTSC/PAL selections change the virtual raster clock.
      // Preserve previously retired fields and begin a fresh phase here;
      // do not reinterpret earlier cost at the newly selected frequency.
      if (cmod == 2 || cmod == 3) {
        const std::uint32_t n = cmod == 2 ? 60000 : 50,
                            d = cmod == 2 ? 1001 : 1;
        if (refresh_num_ != n || refresh_den_ != d) {
          video_epoch_cost_ = cost_;
          video_epoch_frames_ = frames_;
          video_epoch_ends_ = vblank_ends_;
          video_epoch_in_blank_ = frames_ > vblank_ends_;
          video_deadlines_valid_ = false;
          refresh_num_ = n;
          refresh_den_ = d;
        }
        timers_.set_hsync(cmod == 2 ? EeHsyncClock{} : EeHsyncClock{15625, 1});
      }
    }
    return status;
  }
  if (w != 4 || (a & 3))
    return 3;
  const auto v = static_cast<std::uint32_t>(lo);
  if (a >= 0x1000f200 && a < 0x1000f240 && !(a & 15)) {
    const auto id = (a - 0x1000f200) / 16 + 1;
    const auto status = sif_.write_ee(id, v);
    return status;
  }
  if (a >= 0x10000000 && a < 0x10002000)
    return timers_.write(a, v);
  if (a == 0x1000f590) {
    // Shared ENABLER/ENABLEW latch; bit16 suspends new DMA bus progress.
    // CPU FIFO writes and already accepted worker effects remain independent.
    enable_ = v;
    return resume_dma();
  }
  if (a == 0x1000e000) {
    // Release/arbitration cadence does not introduce synchronous DMA latency.
    // MFIFO remains unavailable; from-IPU STADR routing is handled below.
    if ((v & ~0x7f3u) || (((v >> 4) & 3) != 0 && ((v >> 4) & 3) != 3) ||
        (((v >> 6) & 3) && ((v >> 4) & 3) != 3))
      return 3;
    ctrl_ = v;
    return resume_dma();
  }
  if (a == 0x1000e010) {
    // Completion/stall/MFIFO flags are W1C; their masks toggle. BUSERR is
    // unmaskable and the unused high/low bits cannot manufacture IRQ state.
    stat_ = (stat_ & ~(v & 0xe3ff)) ^ (v & 0x63ff0000);
    return 0;
  }
  if (a == 0x1000e020) {
    pcr_ = v;
    return resume_dma();
  }
  if (a == 0x1000e060) {
    stadr_ = v;
    return pump_ipu_drains();
  }
  if (a == 0x1000e030 || a == 0x1000e040 || a == 0x1000e050)
    return v ? 3 : 0;
  if (a == 0x1000f000) {
    intc_stat_ &= ~(v & 0x7fff);
    return 0;
  }
  if (a == 0x1000f010) {
    intc_mask_ ^= v & 0x7fff;
    return 0;
  }
  for (unsigned i = 0; i < bases.size(); ++i) {
    if (a < bases[i] || a >= bases[i] + 0x90)
      continue;
    auto c = channels_[i];
    if (i <= 2 && vif_dma_[i]) {
      if (a - bases[i] || (v & 0x100))
        return 3;
      // An explicit DMAC stop discards only unconsumed captured input. It
      // neither rewinds VIF effects nor publishes a successful completion.
      if (i == 1 && vif1_.owner) {
        Vif1InputProgress final;
        if (const auto status = vif1_.discard_input(vif1_.owner, final))
          return status;
        auto &transfer = *vif_dma_[1];
        if (transfer.remote_sequence) {
          if (final.consumed > transfer.remote_size)
            return 4;
          transfer.cursor = transfer.remote_begin + final.consumed;
          publish_vif_progress(1);
          c = channels_[1];
        }
      }
      vif_dma_[i].reset();
      if (i == 2)
        gif_paths_.request(3, gif_fifo_size_ != 0);
    }
    if (a == bases[i] && !(v & 0x100) && (i == 1 || i == 2 || i == 6)) {
      auto &drain = ipu_drains_[i == 1 ? 0 : i == 2 ? 1 : 2];
      if (drain.sequence) {
        if (const auto status = pump_ipu_drains())
          return status;
        if (drain.sequence)
          return 3;
      }
      drain = {};
    }
    switch (a - bases[i]) {
    case 0:
      c.chcr = v;
      if (v & 0x100) {
        if (!(ctrl_ & 1))
          return 3;
        if (enable_ & 0x10000) {
          channels_[i] = c;
          deferred_dma_[i] = true;
          return 0;
        }
        if (i == 5)
          return arm_sif0(c);
        return transfer(i, c);
      }
      deferred_dma_[i] = false;
      break;
    case 0x10:
      c.madr = v;
      break;
    case 0x20:
      if (v > 0xffff)
        return 3;
      c.qwc = v;
      break;
    case 0x30:
      c.tadr = v;
      break;
    case 0x40:
      c.asr0 = v;
      break;
    case 0x50:
      c.asr1 = v;
      break;
    case 0x80:
      c.sadr = v & 0x3fff;
      break;
    default:
      return 3;
    }
    channels_[i] = c;
    if (i == 3 || i == 4)
      request_ipu_service();
    return 0;
  }
  return 3;
}
std::uint32_t EeDevices::resume_dma() {
  if (dma_enabled()) {
    for (unsigned i = 0; i < channels_.size(); ++i) {
      if (!deferred_dma_[i] ||
          ((pcr_ & 0x80000000) && !(pcr_ & (1u << (16 + i)))))
        continue;
      deferred_dma_[i] = false;
      const auto requested = channels_[i];
      const auto status = i == 5 ? arm_sif0(requested) : transfer(i, requested);
      if (status)
        return status;
    }
  }
  request_ipu_service();
  if (const auto status = pump_ipu_drains())
    return status;
  for (std::uint32_t unit = 0; unit < 2; ++unit)
    if (const auto status = pump_vif(unit))
      return status;
  return pump_gif() ? 0 : 4;
}
std::uint32_t EeDevices::transfer(unsigned index, const Channel &requested) {
#if REEMOTION_ENABLE_PROFILING
  // One whole DMA2 batch, including chain capture and GIF acceptance. Keep the
  // existing DMA timestamp category; the high site bit distinguishes GIF from
  // the older source-chain toSPR records without adding per-qword probes.
  std::optional<profiling::SegmentScope> gif_dma;
  if (index == 2)
    gif_dma.emplace(profiling::PointKind::spr_dma, requested.tadr, 0x80000002);
#endif
  const unsigned drain = (ctrl_ >> 6) & 3;
  if (drain && ((drain == 1 && index == 1) || (drain == 2 && index == 2) ||
                (drain == 3 && index == 6)))
    return transfer_ipu_drain(index, requested);
  if (index == 3 || index == 4)
    return transfer_ipu(index, requested);
  if (index == 9 && ((requested.chcr >> 2) & 3) == 1)
    return transfer_spr_chain(requested);
  if (index == 6)
    return transfer_sif1(requested);
  if (index > 2 && index != 8 && index != 9)
    return 3;
  auto c = requested;
  if ((pcr_ & 0x80000000) && !(pcr_ & (1u << (16 + index))))
    return 3;
  if (view_->protected_count && !view_->protected_ranges)
    return 3;
  const unsigned mode = (c.chcr >> 2) & 3;
  if (mode > 1 || (index > 2 && mode) || (index >= 2 && (c.chcr & 0x40)))
    return 3;
  std::vector<std::byte> packet;
  std::vector<VifDmaSegment> segments;
  std::vector<Copy> copies;
  auto backing = [&](std::uint32_t addr, std::uint32_t n,
                     bool write) -> std::uint8_t * {
    const bool spr = addr & 0x80000000u;
    const auto off = spr ? addr & 0x3fff : addr;
    const auto size = spr ? 0x4000u : 0x02000000u;
    auto *base = spr ? view_->scratchpad : view_->ram;
    if (!base || (addr & 15) || off > size || n > size - off)
      return nullptr;
    if (spr && (addr & 0x7fffc000))
      return nullptr;
    if (write) {
      if (view_->protected_count && !view_->protected_ranges)
        return nullptr;
      for (unsigned j = 0; j < view_->protected_count; ++j) {
        const auto &r = view_->protected_ranges[j];
        if (r.bank == (spr ? 2u : 1u) && off < r.end && r.begin < off + n)
          std::abort(); // DMA cannot mutate protected EE instruction backing.
      }
    }
    return base + off;
  };
  auto append = [&](std::uint32_t addr, std::uint32_t qwc) {
    const auto n = qwc * 16;
    auto *source = backing(addr, n, false);
    if (!source || n > max_transfer - packet.size())
      return false;
    if (index <= 2 && n) {
      auto start = c;
      start.madr = addr;
      start.qwc = qwc;
      auto end = start;
      end.madr += n;
      end.qwc = 0;
      segments.push_back({static_cast<std::uint32_t>(packet.size()),
                          static_cast<std::uint32_t>(packet.size() + n), start,
                          end, true});
    }
    packet.insert(packet.end(), reinterpret_cast<std::byte *>(source),
                  reinterpret_cast<std::byte *>(source + n));
    return true;
  };
  if (index == 1 && !(c.chcr & 1)) {
    const bool reverse =
        vif1_.owner
            ? (vif1_.observation(vif1_.owner).registers[0] & (1u << 23)) != 0
            : vif_[1].reverse();
    if (mode || (c.chcr & 0x40) || !reverse || !graphics_.read_fifo)
      return 3;
    const auto n = c.qwc * 16;
    auto *destination = backing(c.madr, n, true);
    if (!destination)
      return 3;
    for (unsigned at = 0; at < n;) {
      const auto bytes = std::min<unsigned>(n - at, gs_readback_.size());
      std::uint32_t available{};
      const auto status = graphics_.read_fifo(
          graphics_.owner, std::span(gs_readback_).first(bytes), available);
      if (status)
        return status;
      std::memcpy(destination + at, gs_readback_.data(), bytes);
      c.madr += bytes;
      c.qwc -= bytes / 16;
      at += bytes;
      channels_[index] = c; // Publish each committed prefix, never replay it.
    }
    c.chcr &= ~0x100u;
    channels_[index] = c;
    stat_ |= 1u << index;
    return 0;
  }
  if (index <= 2) {
    const bool reverse =
        index == 1 && vif1_.owner
            ? (vif1_.observation(vif1_.owner).registers[0] & (1u << 23)) != 0
            : index < 2 && vif_[index].reverse();
    if ((index < 2 && reverse) || !(c.chcr & 1) || (index == 2 && !gif_.accept))
      return 3;
    if (!mode) {
      if (!append(c.madr, c.qwc))
        return 3;
      c.madr += c.qwc * 16;
    } else {
      if (c.qwc)
        return 3;
      std::array<std::uint32_t, 2> stack{c.asr0, c.asr1};
      unsigned depth = (c.chcr >> 4) & 3;
      if (depth > 2)
        return 3;
      bool finished = false;
      for (unsigned tags = 0; tags < 65536; ++tags) {
        auto *tag = backing(c.tadr, 16, false);
        if (!tag)
          return 3;
        auto word = [&](unsigned at) {
          std::uint32_t x = 0;
          for (unsigned j = 0; j < 4; ++j)
            x |= std::uint32_t(tag[at + j]) << (j * 8);
          return x;
        };
        const auto t = word(0), addr = word(4), q = t & 0xffff;
        if (t & 0x0c000000)
          return 3; // Tag-controlled priority is not modeled.
        const auto id = (t >> 28) & 7;
        if (id == 4)
          return 3; // REFS stall-control is outside this profile.
        const auto following = c.tadr + 16;
        const auto data = id == 0 || id == 3 ? addr : following;
        c.chcr = (c.chcr & 0xffff) | (t & 0xffff0000);
        c.madr = data;
        c.qwc = q;
        const auto tag_segments = segments.size();
        // TTE sends the upper 64 tag bits into the VIF stream before data.
        // They are VIF words, not a second quadword or a DMA address.
        if (requested.chcr & 0x40) {
          if (packet.size() > max_transfer - 8)
            return 3;
          segments.push_back({static_cast<std::uint32_t>(packet.size()),
                              static_cast<std::uint32_t>(packet.size() + 8), c,
                              c, false});
          packet.insert(packet.end(), reinterpret_cast<std::byte *>(tag + 8),
                        reinterpret_cast<std::byte *>(tag + 16));
        }
        if (!append(data, q))
          return 3;
        c.chcr = (c.chcr & 0xffff) | (t & 0xffff0000);
        c.madr = data + q * 16;
        const auto next = following + q * 16;
        if (id == 0 || id == 7) {
          // REFE advances past its tag; END leaves the terminal tag visible.
          if (id == 0)
            c.tadr = following;
          finished = true;
        } else if (id == 1)
          c.tadr = next;
        else if (id == 2)
          c.tadr = addr;
        else if (id == 3)
          c.tadr = following;
        else if (id == 5) {
          if (depth == 2)
            return 3;
          stack[depth++] = next;
          c.tadr = addr;
        } else if (id == 6) {
          if (depth)
            c.tadr = stack[--depth];
          else
            finished = true; // A top-level RET terminates the source chain.
        }
        if (index <= 2 && !segments.empty()) {
          // The controller decodes the tag before sending its upper words:
          // chain/ASR transitions must already be visible during a TTE stall.
          c.asr0 = stack[0];
          c.asr1 = stack[1];
          c.chcr = (c.chcr & ~0x30u) | (depth << 4);
          for (auto j = tag_segments; j < segments.size(); ++j) {
            auto update = [&](Channel &state) {
              state.tadr = c.tadr;
              state.asr0 = c.asr0;
              state.asr1 = c.asr1;
              state.chcr = (state.chcr & ~0x30u) | (depth << 4);
            };
            update(segments[j].before);
            update(segments[j].after);
          }
          segments.back().after = c;
          segments.back().after.qwc = 0;
        }
        if ((requested.chcr & 0x80) && (t & 0x80000000))
          finished = true;
        if (finished)
          break;
      }
      if (!finished)
        return 3;
      c.asr0 = stack[0];
      c.asr1 = stack[1];
      c.chcr = (c.chcr & ~0x30u) | (depth << 4);
    }
    // No device/register effects precede acceptance of the whole packet.
    if (index < 2) {
      vif_dma_[index].emplace(
          VifDma{std::move(packet), std::move(segments), c});
      return pump_vif(index);
    } else {
      vif_dma_[2].emplace(VifDma{std::move(packet), std::move(segments), c});
      gif_paths_.request(3, true);
      return pump_gif() ? 0 : 4;
    }
  } else {
    if ((index == 8 && (c.chcr & 1)) || (index == 9 && !(c.chcr & 1)))
      return 3;
    const auto n = c.qwc * 16;
    auto *ram = backing(c.madr, n, index == 8);
    if (!ram || !view_->scratchpad || (c.sadr & 15))
      return 3;
    if (index == 8) {
      Copy copy{ram, std::vector<std::byte>(n)};
      for (unsigned j = 0; j < n; ++j)
        copy.bytes[j] = std::byte(view_->scratchpad[(c.sadr + j) & 0x3fff]);
      copies.push_back(std::move(copy));
    } else {
      for (unsigned j = 0; j < n; ++j) {
        auto off = (c.sadr + j) & 0x3fff;
        for (unsigned k = 0; k < view_->protected_count; ++k) {
          const auto &r = view_->protected_ranges[k];
          if (r.bank == 2 && r.begin <= off && off < r.end)
            std::abort();
        }
      }
      // Capture overlapping source storage before committing wrapped writes.
      std::vector<std::uint8_t> source(ram, ram + n);
      for (unsigned j = 0; j < n; ++j)
        view_->scratchpad[(c.sadr + j) & 0x3fff] = source[j];
    }
    c.madr += n;
    c.sadr = (c.sadr + n) & 0x3fff;
  }
  for (const auto &copy : copies)
    std::memcpy(copy.destination, copy.bytes.data(), copy.bytes.size());
  c.qwc = 0;
  c.chcr &= ~0x100u;
  channels_[index] = c;
  stat_ |= 1u << index; // Completion follows all data effects.
  return 0;
}
std::uint32_t EeDevices::pump_vif(std::uint32_t index) {
  auto &pending = vif_dma_[index];
  if (!pending)
    return 0;
  const bool enabled =
      dma_enabled() && (!(pcr_ & 0x80000000) || (pcr_ & (1u << (16 + index))));
  if (!enabled && !(index == 1 && vif1_.owner && pending->remote_sequence))
    return 0;
  auto &transfer = *pending;
  VifProgress progress{};
  if (index == 1 && vif1_.owner) {
    if (enabled && !transfer.remote_sequence &&
        transfer.cursor < transfer.bytes.size()) {
      transfer.remote_begin = transfer.cursor;
      transfer.remote_size = std::min<std::uint32_t>(
          4096, transfer.bytes.size() - transfer.cursor);
      const auto status =
          vif1_.input(vif1_.owner,
                      std::span(transfer.bytes)
                          .subspan(transfer.cursor, transfer.remote_size),
                      false, cost_, transfer.remote_sequence);
      if (status)
        return status;
    }
    if (transfer.remote_sequence) {
      Vif1InputProgress remote;
      progress.status =
          vif1_.progress(vif1_.owner, transfer.remote_sequence, remote);
      if (remote.consumed > transfer.remote_size)
        return 4;
      transfer.cursor = transfer.remote_begin + remote.consumed;
      progress.stalled = remote.stalled;
      if (remote.complete)
        transfer.remote_sequence = 0;
    }
  } else {
    progress =
        vif_[index].consume(std::span(transfer.bytes).subspan(transfer.cursor));
    transfer.cursor += progress.consumed;
  }
  if (index == 1 && vif1_.owner
          ? (vif1_.observation(vif1_.owner).registers[0] & 0x800u) != 0
          : vif_[index].interrupt())
    intc_stat_ |= 1u << (4 + index);
  if (!progress.status && transfer.cursor == transfer.bytes.size()) {
    auto completed = transfer.completed;
    completed.chcr &= ~0x100u;
    completed.qwc = 0;
    channels_[index] = completed;
    stat_ |= 1u << index;
    pending.reset();
    return 0;
  }
  publish_vif_progress(index);
  return progress.status; // Publish committed bus progress even on failure.
}
void EeDevices::publish_vif_progress(std::uint32_t index) {
  auto &transfer = *vif_dma_[index];
  while (transfer.segment < transfer.segments.size() &&
         transfer.cursor >= transfer.segments[transfer.segment].end) {
    channels_[index] = transfer.segments[transfer.segment].after;
    ++transfer.segment;
  }
  if (transfer.segment < transfer.segments.size()) {
    const auto &segment = transfer.segments[transfer.segment];
    auto visible = segment.before;
    if (segment.payload) {
      const auto qwords = (transfer.cursor - segment.begin) / 16;
      visible.madr += qwords * 16;
      visible.qwc -= qwords;
    }
    visible.chcr |= 0x100;
    channels_[index] = visible;
  }
}
std::uint32_t EeDevices::reset_vu1() {
  if (!vif1_.owner)
    return 3;
  const auto status = vif1_.reset_vu(vif1_.owner);
  if (!status) {
    vif_dma_[1].reset();
    channels_[1].chcr &= ~0x100u;
  }
  return status;
}
bool EeDevices::pump_gif() {
  while (gif_fifo_size_) {
    const auto count = std::min<std::uint32_t>(
        gif_fifo_size_, gif_fifo_.size() - gif_fifo_begin_);
    auto result = gif_paths_.consume(
        3, std::span(gif_fifo_).subspan(gif_fifo_begin_, count));
    gif_fifo_begin_ = (gif_fifo_begin_ + result.consumed) % gif_fifo_.size();
    gif_fifo_size_ -= result.consumed;
    if (result.status)
      return false;
    if (!result.consumed)
      return true;
  }
  auto &pending = vif_dma_[2];
  if (!pending) {
    gif_paths_.request(3, false);
    return true;
  }
  gif_paths_.request(3, true);
  if (!dma_enabled() || ((pcr_ & 0x80000000) && !(pcr_ & (1u << 18))))
    return true;
  auto &transfer = *pending;
  const auto result =
      gif_paths_.consume(3, std::span(transfer.bytes).subspan(transfer.cursor));
  transfer.cursor += result.consumed;
  if (!result.status && transfer.cursor == transfer.bytes.size()) {
    auto completed = transfer.completed;
    completed.qwc = 0;
    completed.chcr &= ~0x100u;
    channels_[2] = completed;
    stat_ |= 4;
    pending.reset();
    gif_paths_.request(3, false);
  } else
    publish_vif_progress(2);
  return !result.status;
}
bool EeDevices::gif_dma_wake() const noexcept {
  return vif_dma_[2] && (stat_ & (1u << 18)) && dma_enabled() &&
         (!(pcr_ & 0x80000000) || (pcr_ & (1u << 18)));
}
bool EeDevices::advance_vif1() {
  if (!vif1_.owner)
    return true;
  const auto polled = vif1_.poll(vif1_.owner, cost_);
  const auto progress = pump_vif(1);
  if (vif1_.observation(vif1_.owner).registers[0] & 0x800)
    intc_stat_ |= 1u << 5;
  return !polled && !progress;
}
bool EeDevices::vif1_quiescent() const noexcept {
  if (vif_dma_[1] || vif_dma_[2])
    return false;
  if (!vif1_.owner)
    return true;
  const auto &state = vif1_.observation(vif1_.owner);
  return !state.busy && !state.pending && !(state.registers[0] & 0x800);
}
bool EeDevices::graphics_quiescent() const {
  // Retained Path3/FIFO work must still make ordinary cooperative progress.
  if (vif_dma_[2] || gif_fifo_size_)
    return false;
  if (graphics_.quiescent)
    return graphics_.quiescent(graphics_.owner);
  return !graphics_.owner && !graphics_.advance && !graphics_.interrupt &&
         !graphics_.read && !graphics_.write && !graphics_.gif &&
         !graphics_.read_fifo && !graphics_.gif_path && !graphics_.reset_gif;
}
std::uint64_t EeDevices::next_vif1_event() const noexcept {
  // Communication handoff cadence, not an estimate of VU execution cycles.
  const bool enabled =
      dma_enabled() && (!(pcr_ & 0x80000000) || (pcr_ & (1u << 17)));
  if ((!vif1_.owner && !vif_dma_[2]) ||
      (!vif_dma_[2] &&
       !(vif_dma_[1] && (enabled || vif_dma_[1]->remote_sequence)) &&
       (!vif1_.owner || !vif1_.observation(vif1_.owner).busy) &&
       (!vif1_.owner || !vif1_.observation(vif1_.owner).pending)))
    return 0;
  return cost_ <= UINT64_MAX - 2048 ? cost_ + 2048 : 0;
}
bool EeDevices::vif1_dma_wake() const noexcept {
  return vif1_.owner && vif_dma_[1] && (stat_ & (1u << 17)) &&
         (vif_dma_[1]->remote_sequence ||
          (dma_enabled() && (!(pcr_ & 0x80000000) || (pcr_ & (1u << 17)))));
}
std::uint64_t EeDevices::next_frame_event() const noexcept {
  update_video_deadlines();
  return video_start_deadline_;
}
void EeDevices::update_video_deadlines() const noexcept {
  if (video_deadlines_valid_)
    return;
  video_deadlines_valid_ = true;
  video_start_deadline_ = video_end_deadline_ = 0;
  if (!refresh_num_ || !refresh_den_)
    return;
  const auto boundary =
      video_epoch_cost_ +
      ((static_cast<unsigned __int128>(frames_ - video_epoch_frames_) + 1) *
           ee_clock_hz * 8 * refresh_den_ +
       refresh_num_ - 1) /
          refresh_num_;
  video_start_deadline_ =
      boundary <= UINT64_MAX ? static_cast<std::uint64_t>(boundary) : 0;
  using Wide = unsigned __int128;
  const auto offset = video_epoch_in_blank_ ? 1u : 11u;
  const Wide numerator =
      (Wide(vblank_ends_ - video_epoch_ends_) * 10 + offset) * ee_clock_hz * 8 *
      refresh_den_;
  const Wide denominator = Wide(refresh_num_) * 10;
  const Wide end =
      video_epoch_cost_ + (numerator + denominator - 1) / denominator;
  video_end_deadline_ = end <= UINT64_MAX ? static_cast<std::uint64_t>(end) : 0;
}
std::uint64_t EeDevices::next_event() const noexcept {
  const auto frame = next_frame_event();
  const auto timer = timers_.next_event();
  auto next = frame && timer ? std::min(frame, timer) : frame ? frame : timer;
  const auto end = next_vblank_end_event();
  if (end && (!next || end < next))
    next = end;
  return next;
}
std::uint64_t EeDevices::next_vblank_end_event() const noexcept {
  // Preserve existing start boundaries. Like Play!'s functional raster model,
  // blanking lasts one tenth of a period; no physical GS scanline claim.
  update_video_deadlines();
  return video_end_deadline_;
}
bool EeDevices::advance(std::uint64_t cost) {
  intc_observation_valid_ = false;
  if (cost < cost_ || !refresh_num_ || !refresh_den_)
    return false;
  intc_stat_ |= timers_.advance(cost);
  cost_ = cost;
  update_video_deadlines();
  if ((!video_start_deadline_ || cost < video_start_deadline_) &&
      (!video_end_deadline_ || cost < video_end_deadline_))
    return true;
  video_deadlines_valid_ = false;
  const auto count =
      video_epoch_frames_ +
      static_cast<unsigned __int128>(cost - video_epoch_cost_) * refresh_num_ /
          (static_cast<unsigned __int128>(ee_clock_hz) * 8 * refresh_den_);
  if (count > frames_) {
    frames_ = static_cast<std::uint64_t>(count);
    intc_stat_ |= 4;
  }
  using Wide = unsigned __int128;
  const Wide span = Wide(ee_clock_hz) * 8 * refresh_den_;
  const Wide elapsed = Wide(cost - video_epoch_cost_) * refresh_num_ * 10;
  const Wide first = span * (video_epoch_in_blank_ ? 1 : 11);
  vblank_ends_ =
      video_epoch_ends_ +
      (elapsed >= first
           ? static_cast<std::uint64_t>(1 + (elapsed - first) / (span * 10))
           : 0);
  return true;
}
std::uint64_t
EeDevices::next_interrupt_event(std::uint32_t causes) const noexcept {
  causes &= intc_mask_;
  const auto timer = timers_.next_event((causes >> 9) & 15);
  const auto frame = (causes & 4) ? next_frame_event() : 0;
  auto next = frame && timer ? std::min(frame, timer) : frame ? frame : timer;
  const auto vif = (causes & (1u << 5)) ? next_vif1_event() : 0;
  if (vif && (!next || vif < next))
    next = vif;
  return next;
}
EeClockTask EeDevices::clock_task() noexcept {
  return {"ee-devices", this,
          [](void *p, std::uint64_t cost) {
            return static_cast<EeDevices *>(p)->advance(cost);
          },
          [](void *p, std::uint64_t) {
            auto &s = *static_cast<EeDevices *>(p);
            s.intc_observation_until_ = s.next_event();
            s.intc_observation_valid_ = true;
            return s.intc_observation_until_;
          },
          [](void *p, std::uint64_t cost) {
            return static_cast<EeDevices *>(p)->observe_intc(cost);
          }};
}
} // namespace reemotion::runtime
