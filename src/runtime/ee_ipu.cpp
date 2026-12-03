#include "reemotion/runtime/ee_ipu.hpp"
#include "../../third_party/play_ipu/tables.hpp"
#include "ipu_idct.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <cstring>
#if REEMOTION_ENABLE_PROFILING
#include <chrono>
#endif

namespace reemotion::runtime {
namespace {
using namespace play_ipu;
std::span<const Entry> table(unsigned n) {
  switch (n) {
  case 0:
    return increment;
  case 1:
    return type_i;
  case 2:
    return type_p;
  case 3:
    return type_b;
  case 4:
    return motion;
  case 5:
    return dmv;
  case 6:
    return dc_y;
  case 7:
    return dc_c;
  case 8:
    return cbp;
  case 9:
    return coeff0;
  default:
    return coeff1;
  }
}
constexpr unsigned scales[32] = {0,  1,  2,  3,  4,  5,  6,  7,  8,   10, 12,
                                 14, 16, 18, 20, 22, 24, 28, 32, 36,  40, 44,
                                 48, 52, 56, 64, 72, 80, 88, 96, 104, 112};
constexpr unsigned default_iq[64] = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};

} // namespace
EeIpu::EeIpu() {
  for (unsigned i = 0; i < 64; ++i) {
    matrices_[0][i] = default_iq[i];
    matrices_[1][i] = 16;
  }
}
std::uint32_t EeIpu::peek(unsigned n, unsigned offset) const {
  const unsigned start = bit_ + offset, shift = start & 7;
  std::uint64_t v = 0;
  const unsigned bytes = (shift + n + 7) / 8;
  for (unsigned i = 0; i < bytes; ++i)
    v = (v << 8) | fifo_[(begin_ + start / 8 + i) & 127];
  return n ? std::uint32_t(v >> (bytes * 8 - shift - n)) &
                 (n == 32 ? ~0u : ((1u << n) - 1))
           : 0;
}
bool EeIpu::get(unsigned n, std::uint32_t &v) {
  if (available() < n)
    return false;
  v = peek(n);
  consume(n);
  return true;
}
void EeIpu::consume(unsigned n) {
  bit_ += n;
  while (bit_ >= 128 && size_) {
    begin_ = (begin_ + 16) & 127;
    size_ -= 16;
    bit_ -= 128;
  }
}
// Adapted from Play! Framework CVLCTable::TryPeekSymbol: one bit-window read,
// length-ordered constants; no exception, allocation or per-bit virtual call.
int EeIpu::symbol(unsigned tab, std::uint32_t &v, unsigned &bits,
                  bool advance) {
  auto entries = table(tab);
  const auto have = std::min(available(), 32u);
  const auto window = peek(have);
  for (const auto &e : entries) {
    if (e.bits > have)
      return -1;
    if ((window >> (have - e.bits)) == e.code) {
      v = e.value;
      bits = e.bits;
      if (advance)
        consume(bits);
      return 0;
    }
  }
  return -2;
}
// Play! DctCoefficientTable0/1 escape/sign protocol, consumption transactional
// for a complete VLC + run + level (max30bits).
int EeIpu::run_level(unsigned &run, int &level) {
  const bool alt = intra_ && (control_ & 0x200000);
  if (!intra_ && coefficient_ == 0 && available() && peek(1)) {
    if (available() < 2)
      return -1;
    run = 0;
    level = peek(2) & 1 ? -1 : 1;
    consume(2);
    return 0;
  }
  std::uint32_t value{};
  unsigned bits{};
  auto status = symbol(alt ? 10 : 9, value, bits, false);
  if (status)
    return status;
  auto pair = alt ? run1[value] : run0[value];
  run = pair.run;
  if (run == 102) {
    if (available() < bits + 6)
      return -1;
    run = peek(6, bits);
    bits += 6;
    const unsigned count = control_ & 0x800000 ? 8 : 12;
    if (available() < bits + count)
      return -1;
    auto raw = peek(count, bits);
    bits += count;
    level = int(raw);
    if (count == 12) {
      if (raw & 2048)
        level -= 4096;
    } else if (raw == 0 || raw == 128) {
      if (available() < bits + 8)
        return -1;
      level = int(peek(8, bits)) - (raw == 128 ? 256 : 0);
      bits += 8;
    } else if (raw > 128)
      level -= 256;
    if (level == 0)
      return -2;
  } else {
    if (available() < bits + 1)
      return -1;
    level = peek(1, bits) ? -pair.level : pair.level;
    ++bits;
  }
  consume(bits);
  return 0;
}
void EeIpu::finish(std::uint32_t flags) {
  busy_ = false;
  phase_ = 0;
  control_ |= flags;
  irq_ = true;
}
bool EeIpu::flush() {
  const auto n = std::min(128 - out_size_, pending_size_ - pending_at_);
  if (n) {
    const auto start = (out_begin_ + out_size_) & 127;
    const auto first = std::min(n, 128 - start);
    std::memcpy(output_.data() + start, pending_.data() + pending_at_, first);
    if (n > first)
      std::memcpy(output_.data(), pending_.data() + pending_at_ + first,
                  n - first);
  }
  out_size_ += n;
  pending_at_ += n;
  return pending_at_ == pending_size_;
}
void EeIpu::start_blocks() {
  block_ = coefficient_ = 0;
  pattern_ = intra_ ? 63 : 0;
  phase_ = intra_ ? 21 : 20;
}
// Adapted Play! BDEC / ReadDct / ReadDcDiff states. Stable arrays replace
// pointer-connected subcommands; starvation preserves only completed symbols.
bool EeIpu::decode_blocks() {
  profiling::SegmentScope segment(profiling::PointKind::ipu_blocks, command_,
                                  macroblocks_);
  std::uint32_t v{};
  unsigned bits{};
  int status{};
  for (;;) {
    switch (phase_) {
    case 20:
      status = symbol(8, v, bits);
      if (status == -1)
        return false;
      if (status) {
        finish(0x4000);
        return false;
      }
      pattern_ = v;
      phase_ = 21;
      break;
    case 21:
      if (reset_dc_)
        dc_.fill(128 << ((control_ >> 16) & 3));
      control_ = (control_ & ~0x3f00u) | (pattern_ << 8);
      phase_ = 22;
      break;
    case 22:
      if (block_ == 6)
        return true;
      blocks_[block_].fill(0);
      coefficient_ = 0;
      if (!(pattern_ & (1u << (5 - block_)))) {
        ++block_;
        break;
      }
      phase_ = intra_ ? 23 : 25;
      break;
    case 23:
      status = symbol(block_ < 4 ? 6 : 7, v, bits);
      if (status == -1)
        return false;
      if (status) {
        finish(0x4000);
        return false;
      }
      dc_size_ = v;
      phase_ = 24;
      break;
    case 24: {
      if (!get(dc_size_, v))
        return false;
      int diff = int(v);
      if (dc_size_ && v < (1u << (dc_size_ - 1)))
        diff += 1 - (1 << dc_size_);
      auto &dc = dc_[block_ < 4 ? 0 : block_ - 3];
      dc = std::int16_t(dc + diff);
      blocks_[block_][0] = dc;
      coefficient_ = 1;
      phase_ = 25;
      break;
    }
    case 25: {
      const unsigned eob_bits = intra_ && (control_ & 0x200000) ? 4 : 2;
      if (available() < eob_bits)
        return false;
      if (coefficient_ && peek(eob_bits) == (eob_bits == 4 ? 6u : 2u)) {
        consume(eob_bits);
        transform(block_);
        ++block_;
        phase_ = 22;
        break;
      }
      unsigned run{};
      int level{};
      status = run_level(run, level);
      if (status == -1)
        return false;
      if (status || coefficient_ + run >= 64) {
        finish(0x4000);
        return false;
      }
      coefficient_ += run;
      blocks_[block_][coefficient_++] = std::int16_t(level);
      break;
    }
    default:
      return false;
    }
  }
}
void EeIpu::transform(unsigned b) {
  auto &block = blocks_[b];
  const int scale = control_ & 0x400000 ? scales[qsc_] : 2 * qsc_;
  const unsigned *scan =
      control_ & 0x100000 ? play_ipu::inverse1 : play_ipu::inverse0;
  std::array<std::int16_t, 64> ordered;
  // Adapted Play! dequantisation with wide intermediates before saturation.
  for (unsigned i = 0; i < 64; ++i) {
    const int c = block[i], sign = c > 0 ? 1 : c < 0 ? -1 : 0;
    int v = intra_ && i == 0 ? c * (8 >> ((control_ >> 16) & 3))
            : intra_         ? c * int(matrices_[0][i]) * scale / 16
                     : (2 * c + sign) * int(matrices_[1][i]) * scale / 32;
    if (!(intra_ && i == 0) && sign && !(v & 1))
      v = (v - sign) | 1;
    block[i] = std::clamp(v, -2048, 2047);
  }
  for (unsigned i = 0; i < 64; ++i)
    ordered[i] = block[scan[i]];
  block = ordered;
  detail::ipu_idct(block);
}
void EeIpu::arrange() {
  profiling::SegmentScope segment(profiling::PointKind::ipu_layout, command_,
                                  macroblocks_);
  const bool idec = command_ >> 28 == 1;
  for (unsigned b = 0; b < 6; ++b)
    for (unsigned y = 0; y < 8; ++y)
      for (unsigned x = 0; x < 8; ++x) {
        unsigned at = b < 4 ? (dt_ ? ((b / 2) + y * 2) * 16 + (b % 2) * 8 + x
                                   : ((b / 2) * 8 + y) * 16 + (b % 2) * 8 + x)
                            : 256 + (b - 4) * 64 + y * 8 + x;
        const int value = blocks_[b][y * 8 + x];
        const int v = intra_ ? std::clamp(value, 0, 255) : value;
        if (idec)
          raw_[at] = std::clamp(v, 0, 255);
        else {
          pending_[2 * at] = v & 255;
          pending_[2 * at + 1] = (v >> 8) & 255;
        }
      }
  pending_at_ = 0;
  pending_size_ = 768;
  if (idec)
    convert(false);
}
void EeIpu::convert(bool pack) {
  const bool narrow = command_ & 0x8000000, dither = command_ & 0x4000000;
  const bool rgb32 = !pack && !narrow && !thresholds_[0] && !thresholds_[1] &&
                     (command_ >> 28 != 1 || !(command_ & 0x2000000));
#if REEMOTION_ENABLE_PROFILING
  const bool raw_bytes =
      (command_ >> 28 == 7 || command_ >> 28 == 8) && !(bit_ & 7);
  profiling::SegmentScope segment(profiling::PointKind::ipu_convert,
                                  std::uint64_t(command_) |
                                      (std::uint64_t(rgb32) << 32) |
                                      (std::uint64_t(raw_bytes) << 33),
                                  macroblocks_);
#endif
  if (rgb32) {
    // A 4:2:0 chroma sample belongs to four luma pixels. Preserve every
    // documented integer rounding point, sharing only the chroma terms.
    for (unsigned cy = 0; cy < 8; ++cy)
      for (unsigned cx = 0; cx < 8; ++cx) {
        const int cb = int(raw_[256 + cy * 8 + cx]) - 128;
        const int cr = int(raw_[320 + cy * 8 + cx]) - 128;
        const int red = ((204 * cr) >> 6) + 1;
        const int green = ((-104 * cr) >> 6) + ((-50 * cb) >> 6) + 1;
        const int blue = ((258 * cb) >> 6) + 1;
        for (unsigned dy = 0; dy < 2; ++dy)
          for (unsigned dx = 0; dx < 2; ++dx) {
            const auto at = (cy * 2 + dy) * 16 + cx * 2 + dx;
            const int lum = (149 * std::max(0, int(raw_[at]) - 16)) >> 6;
            pending_[at * 4] = std::clamp((lum + red) >> 1, 0, 255);
            pending_[at * 4 + 1] = std::clamp((lum + green) >> 1, 0, 255);
            pending_[at * 4 + 2] = std::clamp((lum + blue) >> 1, 0, 255);
            pending_[at * 4 + 3] = 128;
          }
      }
    pending_at_ = 0;
    pending_size_ = 1024;
    return;
  }
  constexpr int noise[4][4] = {
      {-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};
  std::array<std::uint16_t, 256> rgb16;
  for (unsigned y = 0; y < 16; ++y)
    for (unsigned x = 0; x < 16; ++x) {
      const unsigned at = y * 16 + x;
      int r, g, b, a;
      if (pack) {
        r = raw_[at * 4];
        g = raw_[at * 4 + 1];
        b = raw_[at * 4 + 2];
        a = raw_[at * 4 + 3];
      } else {
        const int lum = (149 * std::max(0, int(raw_[at]) - 16)) >> 6;
        const int cb = int(raw_[256 + (y / 2) * 8 + x / 2]) - 128,
                  cr = int(raw_[320 + (y / 2) * 8 + x / 2]) - 128;
        r = std::clamp((lum + ((204 * cr) >> 6) + 1) >> 1, 0, 255);
        g = std::clamp((lum + ((-104 * cr) >> 6) + ((-50 * cb) >> 6) + 1) >> 1,
                       0, 255);
        b = std::clamp((lum + ((258 * cb) >> 6) + 1) >> 1, 0, 255);
        a = 128;
        if (r < thresholds_[0] && g < thresholds_[0] && b < thresholds_[0]) {
          r = g = b = a = 0;
        } else if (r < thresholds_[1] && g < thresholds_[1] &&
                   b < thresholds_[1])
          a = 64;
        if (command_ >> 28 == 1 && (command_ & 0x2000000)) {
          r ^= 128;
          g ^= 128;
          b ^= 128;
        }
      }
      if (narrow || pack) {
        const int d = dither ? noise[y & 3][x & 3] : 0;
        rgb16[at] = (std::clamp(r + d, 0, 255) >> 3) |
                    ((std::clamp(g + d, 0, 255) >> 3) << 5) |
                    ((std::clamp(b + d, 0, 255) >> 3) << 10) |
                    ((a == 64 ? 1 : 0) << 15);
        if (narrow) {
          pending_[at * 2] = rgb16[at] & 255;
          pending_[at * 2 + 1] = rgb16[at] >> 8;
        }
      } else {
        pending_[at * 4] = r;
        pending_[at * 4 + 1] = g;
        pending_[at * 4 + 2] = b;
        pending_[at * 4 + 3] = a;
      }
    }
  if (pack && !narrow) {
    for (unsigned at = 0; at < 256; ++at) {
      const auto v = rgb16[at];
      unsigned best = 0;
      int distance = 100000;
      for (unsigned i = 0; i < 16; ++i) {
        const int dr = int(v & 31) - int(clut_[i] & 31),
                  dg = int((v >> 5) & 31) - int((clut_[i] >> 5) & 31),
                  db = int((v >> 10) & 31) - int((clut_[i] >> 10) & 31);
        const int d = dr * dr + dg * dg + db * db;
        if (d < distance) {
          distance = d;
          best = i;
        }
      }
      if (at & 1)
        pending_[at / 2] |= best << 4;
      else
        pending_[at / 2] = best;
    }
  }
  pending_at_ = 0;
  pending_size_ = pack && !narrow ? 128 : narrow ? 512 : 1024;
}
EeIpu::Progress EeIpu::step() {
  if (!busy_)
    return progress_ = Progress::idle;
#if REEMOTION_ENABLE_PROFILING
  profiling::SegmentScope segment(profiling::PointKind::ipu_decode, command_,
                                  macroblocks_);
  const auto before = macroblocks_;
#endif
  progress_ = step_impl();
#if REEMOTION_ENABLE_PROFILING
  if (macroblocks_ != before)
    profile_.add(profiling::RuntimeMetric::ipu_macroblocks,
                 macroblocks_ - before);
  if (progress_ == Progress::input)
    profile_.add(profiling::RuntimeMetric::ipu_wait_input);
  if (progress_ == Progress::output)
    profile_.add(profiling::RuntimeMetric::ipu_wait_output);
#endif
  return progress_;
}
EeIpu::Progress EeIpu::step_impl() {
  const auto kind = command_ >> 28;
  std::uint32_t v{};
  unsigned bits{};
  int status{};
  if (pending_at_ < pending_size_) {
    if (!flush())
      return Progress::output;
    pending_at_ = pending_size_ = 0;
    phase_ = kind == 2 ? 31 : kind == 1 ? 30 : 40;
  }
  if (kind == 3) {
    unsigned t = (command_ >> 26) & 3;
    t = t == 0 ? 0 : t == 1 ? std::clamp((control_ >> 24) & 7, 1u, 3u) : t + 2;
    status = symbol(t, data_, bits);
    if (status == -1)
      return Progress::input;
    finish(status ? 0x4000 : 0);
    return Progress::idle;
  }
  if (kind == 4) {
    if (available() < 32)
      return Progress::input;
    data_ = peek(32);
    finish();
    return Progress::idle;
  }
  if (kind == 5 || kind == 6) {
    const unsigned limit = kind == 5 ? 64 : 32;
    while (index_ < limit && get(8, v)) {
      if (kind == 5)
        matrices_[(command_ >> 27) & 1][index_] = v;
      else if (!(index_ & 1))
        clut_[index_ / 2] = v;
      else
        clut_[index_ / 2] |= v << 8;
      ++index_;
    }
    if (index_ == limit) {
      finish();
      return Progress::idle;
    }
    return Progress::input;
  }
  if (kind == 7 || kind == 8) {
    if (!mb_count_) {
      finish();
      return Progress::idle;
    }
    const unsigned count = kind == 8 ? 1024 : 384;
    if (!(bit_ & 7)) {
      // CSC/PACK consume bytes. Once byte aligned, copy only the published
      // FIFO prefix; the generic bit reader remains for shifted input.
      const auto n = std::min(count - index_, available() / 8);
      if (n) {
        const auto start = (begin_ + bit_ / 8) & 127;
        const auto first = std::min(n, 128 - start);
        std::memcpy(raw_.data() + index_, fifo_.data() + start, first);
        if (n > first)
          std::memcpy(raw_.data() + index_ + first, fifo_.data(), n - first);
        index_ += n;
        consume(n * 8);
      }
    } else {
      while (index_ < count && get(8, v))
        raw_[index_++] = v;
    }
    if (index_ != count)
      return Progress::input;
    index_ = 0;
    --mb_count_;
    ++macroblocks_;
    convert(kind == 8);
    flush();
    return Progress::runnable;
  }
  for (;;) {
    switch (phase_) {
    case 10:
      status = symbol(1, mb_type_, bits);
      if (status == -1)
        return Progress::input;
      if (status) {
        finish(0x4000);
        return Progress::idle;
      }
      phase_ = 11;
      break;
    case 11:
      if (command_ & 0x1000000) {
        if (!get(1, v))
          return Progress::input;
        dt_ = v;
      }
      phase_ = 12;
      break;
    case 12:
      if (mb_type_ & 16) {
        if (!get(5, v))
          return Progress::input;
        qsc_ = v;
      }
      intra_ = true;
      reset_dc_ = mb_count_ == 0;
      start_blocks();
      break;
    case 31:
      if (available() < 8)
        return Progress::input;
      if (peek(8) != 0) {
        finish();
        return Progress::idle;
      }
      consume((8 - (bit_ & 7)) & 7);
      phase_ = 32;
      break;
    case 32:
      if (available() < 24)
        return Progress::input;
      v = peek(24);
      if (v == 0) {
        consume(8);
        break;
      }
      finish(v == 1 ? 0x8000 : 0x4000);
      return Progress::idle;
    case 30:
      if (available() < 8)
        return Progress::input;
      if (peek(8) == 0) {
        consume((8 - (bit_ & 7)) & 7);
        phase_ = 32;
        break;
      }
      status = symbol(0, v, bits);
      if (status == -1)
        return Progress::input;
      if (status || (v & 65535) != 1) {
        finish(0x4000);
        return Progress::idle;
      }
      phase_ = 10;
      break;
    default:
      if (!decode_blocks())
        return busy_ ? Progress::input : Progress::idle;
      arrange();
      ++macroblocks_;
      ++mb_count_;
      phase_ = 30;
      flush();
      return Progress::runnable;
    }
  }
}
unsigned EeIpu::input(std::span<const std::byte> bytes) {
  const unsigned count = std::min<unsigned>(bytes.size() & ~15u, input_space());
  if (count) {
    const auto start = (begin_ + size_) & 127;
    const auto first = std::min(count, 128 - start);
    std::memcpy(fifo_.data() + start, bytes.data(), first);
    if (count > first)
      std::memcpy(fifo_.data(), bytes.data() + first, count - first);
  }
  profile_.add(profiling::RuntimeMetric::ipu_input_bytes, count);
  size_ += count;
  consume(0); // Materialize whole skipped input qwords before a partial symbol.
  if (count)
    step();
  return count;
}
unsigned EeIpu::output(std::span<std::byte> bytes) {
  const unsigned n = std::min<unsigned>(bytes.size() & ~15u, out_size_);
  if (n) {
    const auto first = std::min(n, 128 - out_begin_);
    std::memcpy(bytes.data(), output_.data() + out_begin_, first);
    if (n > first)
      std::memcpy(bytes.data() + first, output_.data(), n - first);
  }
  profile_.add(profiling::RuntimeMetric::ipu_output_bytes, n);
  out_begin_ = (out_begin_ + n) & 127;
  out_size_ -= n;
  if (n)
    step();
  return n;
}
std::uint32_t EeIpu::read(std::uint64_t a, std::uint32_t w,
                          unsigned __int128 &out) const {
  if (a < 0x10002000 || a >= 0x10002040 || (w != 4 && w != 8) ||
      (a & (w - 1)) || (a & 8))
    return 3;
  const unsigned kind = command_ >> 28, fp = bit_ && size_ ? 1 : 0,
                 ifc = size_ / 16 - fp;
  const auto count = std::min(32u, available());
  const auto top = count ? peek(count) << (32 - count) : 0;
  std::uint32_t lo{}, hi{};
  const auto base = a & ~15ULL;
  if (base == 0x10002000) {
    lo = kind == 3 || kind == 4 ? data_ : top;
    hi = busy_ && (kind == 1 || kind == 2 || kind == 3 || kind == 4)
             ? 0x80000000
             : 0;
  }
  if (base == 0x10002010)
    lo = control_ | (busy_ ? 0x80000000 : 0) | ifc | ((out_size_ / 16) << 4);
  if (base == 0x10002020)
    lo = (bit_ & 127) | (ifc << 8) | (fp << 16);
  if (base == 0x10002030) {
    lo = top;
    hi = available() < 32 ? 0x80000000 : 0;
  }
  out = w == 8  ? (static_cast<unsigned __int128>(hi) << 32) | lo
        : a & 4 ? hi
                : lo;
  return 0;
}
std::uint32_t EeIpu::write(std::uint64_t a, std::uint32_t w, std::uint64_t lo,
                           std::uint64_t hi) {
  if (a == 0x10007010 && w == 16) {
    if (input_space() < 16)
      return 3;
    std::array<std::byte, 16> b;
    std::memcpy(b.data(), &lo, 8);
    std::memcpy(b.data() + 8, &hi, 8);
    input(b);
    return 0;
  }
  // The SDK also uses SD for IPU_CMD (including BCLR). The command register
  // consumes the low32 bits; its read-only busy half is not another command.
  if ((w != 4 && !(w == 8 && a == 0x10002000)) ||
      (a != 0x10002000 && a != 0x10002010))
    return 3;
  const auto value = std::uint32_t(lo);
  if (a == 0x10002010) {
    control_ = value & 0x07f30000;
    if ((control_ & 0x30000) == 0x30000)
      control_ = (control_ & ~0x30000u) | 0x10000;
    if (value & 0x40000000) {
      begin_ = size_ = bit_ = command_ = index_ = data_ = out_begin_ =
          out_size_ = pending_size_ = pending_at_ = phase_ = 0;
      thresholds_.fill(0);
      busy_ = false;
      irq_ = true;
    }
    return 0;
  }
  const unsigned kind = value >> 28;
  if (kind > 9 || (busy_ && kind != 0))
    return 3;
  profile_.add(profiling::RuntimeMetric::ipu_commands);
  command_ = value;
  index_ = 0;
  control_ &= ~0xc000u;
  if (kind == 0) {
    begin_ = size_ = 0;
    bit_ = value & 127;
    finish();
    return 0;
  }
  if (kind == 9) {
    thresholds_ = {std::uint16_t(value & 511),
                   std::uint16_t((value >> 16) & 511)};
    finish();
    return 0;
  }
  busy_ = true;
  pending_at_ = pending_size_ = 0;
  phase_ = 0;
  if (kind >= 1 && kind <= 5)
    consume(value & 63);
  mb_count_ = 0;
  dt_ = 0;
  qsc_ = (value >> 16) & 31;
  if (kind == 2) {
    intra_ = value & 0x8000000;
    reset_dc_ = value & 0x4000000;
    dt_ = (value >> 25) & 1;
    start_blocks();
  }
  if (kind == 1)
    phase_ = 10;
  if (kind == 7 || kind == 8) {
    mb_count_ = value & 2047;
    phase_ = 40;
  }
  step();
  return 0;
}
} // namespace reemotion::runtime
