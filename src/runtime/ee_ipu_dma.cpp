#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <cstring>
namespace reemotion::runtime {
std::uint8_t *EeDevices::ipu_memory(std::uint32_t a, unsigned n,
                                    bool write) const {
  const bool spr = a & 0x80000000;
  const auto offset = spr ? a & 0x3fff : a;
  const unsigned size = spr ? 16384 : 32 * 1024 * 1024;
  auto *base = spr ? view_->scratchpad : view_->ram;
  if (!base || (a & 15) || (spr && (a & 0x7fffc000)) || offset > size ||
      n > size - offset)
    return nullptr;
  if (write) {
    if (view_->protected_count && !view_->protected_ranges)
      return nullptr;
    for (unsigned i = 0; i < view_->protected_count; ++i) {
      const auto &r = view_->protected_ranges[i];
      if (r.bank == (spr ? 2u : 1u) && offset < r.end && r.begin < offset + n)
        return nullptr;
    }
  }
  return base + offset;
}
std::uint32_t EeDevices::transfer_ipu(unsigned index, const Channel &c) {
  const auto mode = (c.chcr >> 2) & 3;
  if (!ipu_ || (index == 3 && ((c.chcr & 1) || mode)) ||
      (index == 4 && (!(c.chcr & 1) || mode > 1)) || (c.chcr & 0x40) ||
      (!mode && !c.qwc))
    return 3;
  if (c.qwc && !ipu_memory(c.madr, c.qwc * 16, index == 3))
    return 3;
  channels_[index] = c;
  if (index == 4)
    ipu_chain_end_ =
        !mode ||
        (c.qwc && (((c.chcr >> 28) & 7) == 0 || ((c.chcr >> 28) & 7) == 7 ||
                   ((c.chcr & 0x80) && (c.chcr & 0x80000000))));
  request_ipu_service();
  return 0;
}
void EeDevices::finish_ipu_dma() {
  for (unsigned index : {3u, 4u}) {
    auto &c = channels_[index];
    if ((c.chcr & 0x100) && !c.qwc && (index == 3 || ipu_chain_end_)) {
      c.chcr &= ~0x100u;
      stat_ |= 1u << index;
    }
  }
}
void EeDevices::request_ipu_service() {
  if (!ipu_)
    return;
  auto permitted = [&](unsigned index) {
    return dma_enabled() && (channels_[index].chcr & 0x100) &&
           (!(pcr_ & 0x80000000) || (pcr_ & (1u << (16 + index))));
  };
  ipu_service_pending_ =
      ipu_->progress() == EeIpu::Progress::runnable ||
      (permitted(4) &&
       ((!channels_[4].qwc && ipu_chain_end_) || ipu_->input_space())) ||
      (permitted(3) && (!channels_[3].qwc || ipu_->output_size()));
  ipu_live_ = ipu_service_pending_ || ipu_->busy();
}
std::uint32_t EeDevices::pump_ipu() {
  if (!ipu_)
    return 0;
  profiling::SegmentScope segment(profiling::PointKind::ipu, cost_,
                                  channels_[4].madr);
  ipu_service_pending_ = false;
  auto permitted = [&](unsigned index) {
    return dma_enabled() && (channels_[index].chcr & 0x100) &&
           (!(pcr_ & 0x80000000) || (pcr_ & (1u << (16 + index))));
  };
  auto &in = channels_[4];
  auto &out = channels_[3];
  unsigned tags{};
  for (;;) {
    if (ipu_stop_ && ipu_stop_->stop_requested())
      return 4;
    bool progressed{};
    // Tags and payload are read only when the device can accept the next
    // prefix. No pre-capture of a future source-chain or borrowed RAM pointer.
    if (permitted(4) && !in.qwc && !ipu_chain_end_ && ipu_->input_space()) {
      if (++tags > 65536)
        return 3;
      auto *bytes = ipu_memory(in.tadr, 16, false);
      if (!bytes)
        return 3;
      std::uint32_t t{}, addr{};
      std::memcpy(&t, bytes, 4);
      std::memcpy(&addr, bytes + 4, 4);
      const unsigned id = (t >> 28) & 7, following = in.tadr + 16;
      // toIPU has no CALL/RET address stack. PCE and TTE remain unsupported.
      if ((t & 0x0c000000) || id == 5 || id == 6 || (in.chcr & 0x30))
        return 3;
      in.chcr = (in.chcr & 65535) | (t & 0xffff0000);
      in.qwc = t & 65535;
      in.madr = id == 0 || id == 3 || id == 4 ? addr : following;
      if (id == 0 || id == 3 || id == 4)
        in.tadr = following;
      else if (id == 1)
        in.tadr = following + in.qwc * 16;
      else if (id == 2)
        in.tadr = addr;
      ipu_chain_end_ =
          id == 0 || id == 7 || ((in.chcr & 0x80) && (t & 0x80000000));
      progressed = true;
    }
    // The actual hardware FIFO remains128bytes. Acceptance, never an enqueue,
    // advances DMA4. The next iteration can use only newly available credit.
    const unsigned input =
        permitted(4) ? std::min(in.qwc * 16, ipu_->input_space()) : 0;
    if (input) {
      auto *source = ipu_memory(in.madr, input, false);
      if (!source)
        return 3;
      const auto accepted =
          ipu_->input({reinterpret_cast<const std::byte *>(source), input});
      if (accepted != input)
        return 4;
      in.madr += accepted;
      in.qwc -= accepted / 16;
      ipu_profile_.add(profiling::RuntimeMetric::ipu_dma_accepted_bytes,
                       accepted);
      progressed = true;
    }
    const unsigned output =
        permitted(3) ? std::min(out.qwc * 16, ipu_->output_size()) : 0;
    if (output) {
      auto *destination = ipu_memory(out.madr, output, true);
      if (!destination)
        return 3;
      // Validation is outside the pixel/byte loop. The EE owner performs the
      // real write, retaining the ordinary code-write fault/invalidation path.
      const auto produced =
          ipu_->output({reinterpret_cast<std::byte *>(destination), output});
      if (produced != output)
        return 4;
      out.madr += produced;
      out.qwc -= produced / 16;
      if (((ctrl_ >> 4) & 3) == 3)
        stadr_ = out.madr;
      ipu_profile_.add(profiling::RuntimeMetric::ipu_dma_produced_bytes,
                       produced);
      progressed = true;
    }
    finish_ipu_dma();
    if (ipu_->take_interrupt())
      intc_stat_ |= 1u << 8;
    if (output && pump_ipu_drains())
      return 4;
    if (!progressed && ipu_->progress() != EeIpu::Progress::runnable)
      break;
    // step() retires at most one macroblock and retains starvation state.
    ipu_->step();
  }
  ipu_live_ = ipu_->busy();
  return 0;
}
bool EeDevices::advance_ipu(std::uint64_t now) {
  if (now < cost_)
    return false;
  cost_ = now;
  if (!ipu_live_ && !ipu_drains_active_)
    return true;
  intc_observation_valid_ = false;
  return pump_ipu() == 0 && pump_ipu_drains() == 0;
}
// The reached SDK movie path stages decoded reference images through source-
// chain toSPR. Commit each validated payload once, with bounded wrapped copies.
std::uint32_t EeDevices::transfer_spr_chain(const Channel &requested) {
  profiling::SegmentScope segment(profiling::PointKind::spr_dma, requested.tadr,
                                  requested.qwc);
  if (!(requested.chcr & 1) || (requested.chcr & 0x40) || (requested.sadr & 15))
    return 3;
  auto c = requested;
  unsigned depth = (c.chcr >> 4) & 3;
  if (depth > 2)
    return 3;
  std::array<std::uint32_t, 2> stack{c.asr0, c.asr1};
  for (unsigned tags = 0; tags < 65536; ++tags) {
    unsigned id = 1;
    bool end = false;
    if (!c.qwc) {
      auto *p = ipu_memory(c.tadr, 16, false);
      if (!p)
        return 3;
      std::uint32_t t{}, addr{};
      std::memcpy(&t, p, 4);
      std::memcpy(&addr, p + 4, 4);
      if (t & 0x0c000000)
        return 3;
      id = (t >> 28) & 7;
      const auto following = c.tadr + 16;
      c.chcr = (c.chcr & 65535) | (t & 0xffff0000);
      c.qwc = t & 65535;
      c.madr = id == 0 || id == 3 || id == 4 ? addr : following;
      const auto after = following + c.qwc * 16;
      end = id == 0 || id == 7 || ((c.chcr & 0x80) && (t & 0x80000000));
      if (id == 0 || id == 3 || id == 4)
        c.tadr = following;
      else if (id == 1)
        c.tadr = after;
      else if (id == 2)
        c.tadr = addr;
      else if (id == 5) {
        if (depth == 2)
          return 3;
        stack[depth++] = after;
        c.tadr = addr;
      } else if (id == 6) {
        if (depth)
          c.tadr = stack[--depth];
        else
          end = true;
      }
    }
    const unsigned size = c.qwc * 16;
    auto *source = ipu_memory(c.madr, size, false);
    if (!source || !view_->scratchpad)
      return 3;
    // Validate each contiguous destination span before the payload's effects.
    const unsigned first = std::min(size, 16384 - c.sadr);
    if (!ipu_memory(0x80000000 | c.sadr, first, true) ||
        (size > first &&
         !ipu_memory(0x80000000, std::min(size - first, 16384u), true)))
      return 3;
    for (unsigned at = 0; at < size;) {
      const auto n = std::min(size - at, 16384 - c.sadr);
      std::memmove(view_->scratchpad + c.sadr, source + at, n);
      at += n;
      c.sadr = (c.sadr + n) & 16383;
    }
    c.madr += size;
    c.qwc = 0;
    c.asr0 = stack[0];
    c.asr1 = stack[1];
    c.chcr = (c.chcr & ~0x30u) | (depth << 4);
    channels_[9] = c;
    if (end) {
      channels_[9].chcr &= ~0x100u;
      stat_ |= 1u << 9;
      return 0;
    }
  }
  return 3;
}
std::uint32_t EeDevices::transfer_ipu_drain(unsigned index, const Channel &c) {
  const unsigned mode = (c.chcr >> 2) & 3;
  if (!(c.chcr & 1) || (c.chcr & 0x40) || mode > 1)
    return 3;
  if (index == 6 && !sif1_.accept_fifo)
    return 3;
  auto &d = ipu_drains_[index == 1 ? 0 : index == 2 ? 1 : 2];
  d = {};
  d.active = true;
  d.tag = c.qwc != 0;
  d.end = mode == 0;
  channels_[index] = c;
  ipu_drains_active_ = true;
  return pump_ipu_drains();
}
std::uint32_t EeDevices::pump_ipu_drains() {
  if (!ipu_drains_active_)
    return 0;
  constexpr unsigned indices[]{1, 2, 6};
  bool active = false;
  for (unsigned slot = 0; slot < 3; ++slot) {
    auto &d = ipu_drains_[slot];
    if (!d.active)
      continue;
    auto &c = channels_[indices[slot]];
    d.blocked = false;
    const bool enabled =
        dma_enabled() &&
        (!(pcr_ & 0x80000000) || (pcr_ & (1u << (16 + indices[slot]))));
    for (unsigned turn = 0; turn < 64; ++turn) {
      if (d.size) {
        unsigned accepted = d.cursor;
        std::uint32_t status{};
        if (slot == 0 && vif1_.owner) {
          if (!d.sequence && enabled) {
            status = vif1_.input(vif1_.owner, std::span(d.bytes).first(d.size),
                                 false, cost_, d.sequence);
            if (status)
              return status;
          }
          if (d.sequence) {
            Vif1InputProgress progress;
            status = vif1_.progress(vif1_.owner, d.sequence, progress);
            if (status)
              return status;
            accepted = progress.consumed;
            if (accepted > d.size)
              return 4;
            if (progress.complete)
              d.sequence = 0;
          }
        } else if (enabled) {
          if (slot == 0) {
            auto result = vif_[1].consume(
                std::span(d.bytes).subspan(d.cursor, d.size - d.cursor));
            status = result.status;
            accepted += result.consumed;
          } else if (slot == 1) {
            gif_paths_.request(3, true);
            auto result = gif_paths_.consume(
                3, std::span(d.bytes).subspan(d.cursor, d.size - d.cursor));
            status = result.status;
            accepted += result.consumed;
          } else {
            status = sif1_.accept_fifo(sif1_.owner,
                                       std::span(d.bytes).first(d.size));
            if (!status)
              accepted = d.size;
          }
          if (status)
            return status;
        }
        d.cursor = accepted;
        c.madr = d.begin + (accepted / 16) * 16;
        c.qwc = d.qwc - accepted / 16;
        if (d.cursor != d.size) {
          d.blocked = true;
          break;
        }
        d.size = d.cursor = 0;
      }
      if (!enabled) {
        d.blocked = true;
        break;
      }
      if (!c.qwc) {
        if (d.tag && d.end) {
          c.chcr &= ~0x100u;
          stat_ |= 1u << indices[slot];
          d.active = false;
          if (slot == 1)
            gif_paths_.request(3, false);
          break;
        }
        const auto mode = (c.chcr >> 2) & 3;
        if (!mode) {
          c.chcr &= ~0x100u;
          stat_ |= 1u << indices[slot];
          d.active = false;
          break;
        }
        auto *p = ipu_memory(c.tadr, 16, false);
        if (!p)
          return 3;
        std::uint32_t t{}, address{};
        std::memcpy(&t, p, 4);
        std::memcpy(&address, p + 4, 4);
        if (t & 0x0c000000)
          return 3;
        const unsigned id = (t >> 28) & 7, following = c.tadr + 16,
                       q = t & 65535;
        if (slot == 2 && (id == 5 || id == 6))
          return 3;
        unsigned depth = (c.chcr >> 4) & 3;
        if (depth > 2)
          return 3;
        c.chcr = (c.chcr & 65535) | (t & 0xffff0000);
        c.qwc = q;
        c.madr = id == 0 || id == 3 || id == 4 ? address : following;
        const unsigned after = following + q * 16;
        d.refs = id == 4;
        d.end = id == 0 || id == 7 || ((c.chcr & 0x80) && (t & 0x80000000));
        d.tag = true;
        if (id == 0 || id == 3 || id == 4)
          c.tadr = following;
        else if (id == 1)
          c.tadr = after;
        else if (id == 2)
          c.tadr = address;
        else if (id == 5) {
          if (depth == 2)
            return 3;
          (depth++ ? c.asr1 : c.asr0) = after;
          c.tadr = address;
        } else if (id == 6) {
          if (depth)
            c.tadr = --depth ? c.asr1 : c.asr0;
          else
            d.end = true;
        }
        c.chcr = (c.chcr & ~0x30u) | (depth << 4);
        if (!c.qwc)
          continue;
      }
      unsigned size = std::min(c.qwc * 16, 4096u);
      if (d.refs && ((ctrl_ >> 4) & 3) == 3 && ((ctrl_ >> 6) & 3) == slot + 1) {
        const auto available = c.madr < stadr_ ? (stadr_ - c.madr) & ~15u : 0;
        size = std::min(size, available);
        if (!size) {
          stat_ |= 1u << 13;
          d.blocked = true;
          break;
        }
      }
      const auto *source = ipu_memory(c.madr, size, false);
      if (!source)
        return 3;
      std::memcpy(d.bytes.data(), source, size);
      d.size = size;
      d.cursor = 0;
      d.begin = c.madr;
      d.qwc = c.qwc;
    }
    active |= d.active;
    // Only a copied prefix or asynchronous VIF request needs another handoff;
    // a REFS boundary waits for actual STADR progress without periodic polling.
    if (d.active && (!d.blocked || d.sequence))
      ipu_live_ = true;
  }
  ipu_drains_active_ = active;
  return 0;
}
} // namespace reemotion::runtime
