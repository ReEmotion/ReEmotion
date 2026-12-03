#include "formats.hpp"
#include "profiling.hpp"
#include "reemotion/gs/gs.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace reemotion::gs {
namespace {
Error invalid(std::string text) { return {{}, std::move(text)}; }
std::uint64_t bits(std::uint64_t v, unsigned n, unsigned w) {
  return (v >> n) & ((1ULL << w) - 1);
}
std::uint64_t read64(const std::byte *p) {
  std::uint64_t v = 0;
  for (unsigned n = 0; n < 8; ++n)
    v |= std::uint64_t(std::to_integer<unsigned>(p[n])) << (n * 8);
  return v;
}
} // namespace
Result<PixelLocation> pixel_location(unsigned psm, unsigned base,
                                     unsigned width, unsigned x, unsigned y) {
  // GS manual, local-memory page/block/column organization. Tables describe
  // a single page; page selection uses the buffer width, not texture width.
  static constexpr unsigned block32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21},
                                             {2, 3, 6, 7, 18, 19, 22, 23},
                                             {8, 9, 12, 13, 24, 25, 28, 29},
                                             {10, 11, 14, 15, 26, 27, 30, 31}};
  static constexpr unsigned block16[8][4] = {
      {0, 2, 8, 10},    {1, 3, 9, 11},    {4, 6, 12, 14},   {5, 7, 13, 15},
      {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
  static constexpr unsigned block16s[8][4] = {
      {0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26},  {9, 11, 25, 27},
      {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
  if (!width || width % 64 || width > 4032 || base >= 4U * 1024 * 1024)
    return failure(invalid("Invalid GS pixel address parameters"));
  std::uint64_t address;
  unsigned shift = 0;
  if (psm == 0 || psm == 1 || psm == 0x30 || psm == 0x31 || psm == 0x1b ||
      psm == 0x24 || psm == 0x2c) {
    const unsigned xx = x & 63, yy = y & 31;
    const unsigned column = (yy & 7) / 2;
    const unsigned word = ((xx & 1) | ((xx & 6) << 1) | ((yy & 1) << 1));
    address = base + ((std::uint64_t(y / 32) * (width / 64) + x / 64) * 8192) +
              block32[yy / 8][xx / 8] * 256 + column * 64 + word * 4;
    if (psm == 0x1b || psm == 0x24 || psm == 0x2c) {
      address += 3;
      shift = psm == 0x2c ? 4 : 0;
    }
  } else if (half_format(psm)) {
    const unsigned xx = x & 63, yy = y & 63;
    const unsigned half =
        ((xx & 1) << 1) | ((xx & 6) << 2) | ((xx & 8) >> 3) | ((yy & 1) << 2);
    address = base + ((std::uint64_t(y / 64) * (width / 64) + x / 64) * 8192) +
              (psm == 0x3a || psm == 0x0a ? block16s[yy / 8][xx / 16]
                                          : block16[yy / 8][xx / 16]) *
                  256 +
              ((yy & 7) / 2) * 64 + half * 2;
  } else if (psm == 0x13 || psm == 0x14) {
    const unsigned ph = page_height(psm), xx = x & 127, yy = y & (ph - 1);
    const unsigned bx = xx / (psm == 0x13 ? 16 : 32), by = yy / 16;
    const unsigned block = psm == 0x13 ? block32[by][bx] : block16[by][bx];
    unsigned element;
    if (psm == 0x13)
      element = ((xx & 1) << 2) | ((xx & 2) << 3) |
                (((xx >> 2 ^ yy >> 1 ^ yy >> 2) & 1) << 5) | ((xx & 8) >> 2) |
                ((yy & 1) << 3) | ((yy & 2) >> 1) | ((yy & 4) << 4) |
                ((yy & 8) << 4);
    else {
      element = ((xx & 1) << 3) | ((xx & 2) << 4) |
                (((xx >> 2 ^ yy >> 1 ^ yy >> 2) & 1) << 6) | ((xx & 24) >> 2) |
                ((yy & 1) << 4) | ((yy & 2) >> 1) | ((yy & 12) << 5);
      shift = (element & 1) * 4;
      element >>= 1;
    }
    address = base + (std::uint64_t(y / ph) * (width / 128) + x / 128) * 8192 +
              block * 256 + element;
  } else
    return failure(
        invalid("Unsupported GS pixel storage format " + std::to_string(psm)));
  // The Z bank XOR applies to the absolute address, including a TBP/SBP
  // which is not page aligned (GSOffset::PAHelper in the pinned reference).
  if (depth_format(psm))
    address ^= 0x1800;
  return PixelLocation{std::uint32_t(address & 0x3fffff), shift,
                       transfer_bits(psm)};
}
Result<std::uint32_t> pixel_address(unsigned psm, unsigned base, unsigned width,
                                    unsigned x, unsigned y) {
  if (index4_format(psm))
    return failure(invalid("Four-bit GS pixels require pixel_location"));
  auto location = pixel_location(psm, base, width, x, y);
  if (!location)
    return failure(location.error());
  return location->byte_offset;
}
struct Core::Impl {
  Backend &backend;
  std::array<std::uint64_t, 128> r{};
  Scanout scan;
  std::array<Vertex, 3> vertices{};
  unsigned vertex_count{}, strip_parity{};
  Vertex current{};
  float packed_q = 1;
  std::array<std::uint32_t, 2> cbp{};
  unsigned loops{}, nregs{}, reg_index{}, flag{};
  std::uint64_t reglist{}, prim{};
  struct Parser {
    unsigned loops{}, nregs{}, reg_index{}, flag{};
    std::uint64_t reglist{};
    float q = 1;
  };
  std::array<Parser, 3> parsers{};
  std::uint32_t parser_path = 3;
  bool pre{}, failed{};
  unsigned events{};
  std::uint64_t signal_label{};
  std::string message;
  // IMAGE/HWREG share a bounded partial-pixel stream across tags and DMA.
  // TRXDIR flushes complete pixels, discards only a partial tail and captures
  // the next rectangle. FIFO staging is separate from canonical GPU VRAM.
  std::vector<std::byte> image;
  std::uint32_t image_expected{}, image_received{}, image_first{},
      download_at{};
  std::uint64_t transfer_blit{}, transfer_position{}, transfer_size{};
  unsigned direction = 3;
  bool bus_reverse{}, feedback_suspended{};
  std::array<std::byte, 65536> fifo{};
  std::uint32_t fifo_begin{}, fifo_size{};
  static constexpr std::uint32_t image_capacity = 65536;
  bool flush_image() {
    if (image.empty())
      return true;
    const auto count = bits(transfer_size, 0, 12) * bits(transfer_size, 32, 12);
    const auto bpp = transfer_bits(bits(transfer_blit, 56, 6));
    auto pixels =
        std::min<std::uint32_t>(count - image_first, image.size() * 8 / bpp);
    if (bpp == 4 && image_received < image_expected)
      pixels &= ~1u;
    if (!pixels)
      return true;
    const auto bytes = (pixels * bpp + 7) / 8;
    const auto data = std::span<const std::byte>(image).first(bytes);
    const bool ok =
        image_first == 0 && pixels == count
            ? backend.upload(transfer_blit, transfer_position, transfer_size,
                             data)
            : backend.upload_range(transfer_blit, transfer_position,
                                   transfer_size, image_first, pixels, data);
    if (!ok)
      return fail(backend.error().empty() ? "GS backend rejected transfer range"
                                          : backend.error());
    image_first += pixels;
    image.erase(image.begin(), image.begin() + bytes);
    if (image_first == count) {
      direction = 3;
      image.clear();
    }
    return true;
  }
  bool image_input(std::span<const std::byte> data) {
    if (direction != 0)
      return true;
    while (!data.empty() && image_received < image_expected) {
      const auto n =
          std::min<std::size_t>({data.size(), image_capacity - image.size(),
                                 image_expected - image_received});
      image.insert(image.end(), data.begin(), data.begin() + n);
      image_received += n;
      data = data.subspan(n);
      if ((image.size() == image_capacity ||
           image_received == image_expected) &&
          !flush_image())
        return false;
    }
    return true;
  }
  Impl(Backend &b) : backend(b) { r[0x1a] = 1; }
  bool fail(std::string text) {
    message = std::move(text);
    failed = true;
    return false;
  }
  bool texture_state(std::uint64_t tex0) {
    if (!index_format(bits(tex0, 20, 6)))
      return true;
    const unsigned cld = bits(tex0, 61, 3), pointer = bits(tex0, 37, 14);
    if (cld > 5)
      return fail("Reserved GS CLD control");
    if (!cld || (cld == 4 && cbp[0] == pointer) ||
        (cld == 5 && cbp[1] == pointer))
      return true;
    if (!backend.load_clut({tex0, r[0x1c]}))
      return fail(backend.error());
    if (cld == 2 || cld == 4)
      cbp[0] = pointer;
    if (cld == 3 || cld == 5)
      cbp[1] = pointer;
    return true;
  }
  void automatic_mips(unsigned context, std::uint64_t tex0) {
    const unsigned psm = bits(tex0, 20, 6), tw = bits(tex0, 26, 4);
    if (!(r[0x14 + context] & (1u << 9)) ||
        (!color_format(psm) && !index_format(psm)))
      return;
    const unsigned storage = half_format(psm) ? 16
                             : psm == 0x13    ? 8
                             : psm == 0x14    ? 4
                                              : 32;
    if (tw < 5 || tw > (storage < 32 ? 10u : 9u))
      return;
    // TEX0 writes generate only MIPTBP1. MTBA uses square width-derived
    // storage, independent of TH, TBW and MXL, with a one-block minimum.
    unsigned bp = bits(tex0, 0, 14), bw = std::max(1u, (1u << tw) / 64),
             size = ((1u << tw) * (1u << tw) * storage) / 2048;
    std::uint64_t value = 0;
    for (unsigned level = 0; level < 3; ++level) {
      bp += size;
      bw = std::max(bw / 2, 1u);
      value |= std::uint64_t((bp & 0x3fff) | (bw << 14)) << (level * 20);
      size = std::max(size / 4, 1u);
    }
    r[0x34 + context] = value;
  }
  bool kick(std::uint64_t value, bool adc) {
    const unsigned context = (prim >> 9) & 1;
    const auto offset = r[0x18 + context];
    current.x = (int(value & 0xffff) - int(offset & 0xffff)) / 16.0f;
    current.y =
        (int((value >> 16) & 0xffff) - int((offset >> 32) & 0xffff)) / 16.0f;
    current.z = std::uint32_t(value >> 32);
    const unsigned type = prim & 7;
    if (type == 7)
      return fail("Unsupported GS primitive " + std::to_string(type));
    vertices[vertex_count++] = current;
    const unsigned required = type == 0 ? 1 : type <= 2 || type == 6 ? 2 : 3;
    if (vertex_count < required)
      return true;
    Draw d;
    d.primitive = type;
    d.frame = r[0x4c + context];
    d.zbuf = r[0x4e + context];
    d.tex0 = r[6 + context];
    d.tex1 = r[0x14 + context];
    d.miptbp = {r[0x34 + context], r[0x36 + context]};
    d.clamp = r[8 + context];
    d.texa = r[0x3b];
    d.alpha = r[0x42 + context];
    d.test = r[0x47 + context];
    d.textured = prim & 16;
    d.blend = prim & 64;
    d.color_clamp = r[0x46] & 1;
    d.stq = d.textured && !(prim & 256);
    d.pabe = r[0x49] & 1;
    d.fba = r[0x4a + context] & 1;
    d.fog_enabled = prim & 32;
    d.fog_color = std::uint32_t(r[0x3d]) & 0xffffff;
    d.dither = r[0x45] & 1;
    d.dimx = r[0x44];
    d.scan_mask = r[0x22] & 3;
    d.aa1 = (prim & 128) && type != 0 && type != 6;
    if (d.scan_mask == 1)
      return fail("Reserved GS SCANMSK mode");
    if (d.textured && bits(d.tex1, 6, 3) > 5)
      return fail("Reserved GS texture minification filter");
    const auto s = r[0x40 + context];
    d.scissor_x = bits(s, 0, 11);
    d.scissor_y = bits(s, 32, 11);
    d.scissor_w =
        bits(s, 16, 11) >= d.scissor_x ? bits(s, 16, 11) - d.scissor_x + 1 : 0;
    d.scissor_h =
        bits(s, 48, 11) >= d.scissor_y ? bits(s, 48, 11) - d.scissor_y + 1 : 0;
    if (type == 6) {
      const auto a = vertices[0], b = vertices[1];
      auto ab = b, ba = b, aa = a;
      ab.y = a.y;
      ab.v = a.v;
      ab.t = a.t;
      ba.x = a.x;
      ba.u = a.u;
      ba.s = a.s;
      aa.z = b.z;
      // A sprite has constant Z and uses the drawing vertex's Q.
      aa.q = ab.q = ba.q = b.q;
      aa.fog = ab.fog = ba.fog = b.fog;
      d.vertices = {aa, ab, b, aa, b, ba};
      d.count = 6;
    } else {
      std::copy_n(vertices.begin(), required, d.vertices.begin());
      if (type == 4 && (strip_parity & 1))
        std::swap(d.vertices[0], d.vertices[1]);
      d.count = required;
    }
    if (d.stq) {
      const auto width = double(1u << bits(d.tex0, 26, 4));
      const auto height = double(1u << bits(d.tex0, 30, 4));
      for (unsigned i = 0; i < d.count; ++i) {
        const auto &v = d.vertices[i];
        if (!std::isfinite(v.s) || !std::isfinite(v.t) || !std::isnormal(v.q) ||
            v.q <= 0 || std::abs(double(v.s) * width / v.q) > 2047 ||
            std::abs(double(v.t) * height / v.q) > 2047)
          return fail("Unsupported GS STQ coordinates");
      }
    }
    if (type == 6 || !(prim & 8))
      for (auto &v : d.vertices)
        v.color = current.color;
    if (type == 2) {
      vertices[0] = vertices[1];
      vertex_count = 1;
    } else if (type == 4) {
      vertices[0] = vertices[1];
      vertices[1] = vertices[2];
      vertex_count = 2;
      ++strip_parity;
    } else if (type == 5) {
      vertices[1] = vertices[2];
      vertex_count = 2;
    } else
      vertex_count = 0;
    if (adc || !d.scissor_w || !d.scissor_h)
      return true;
    if (!backend.draw(d))
      return fail(backend.error());
    return true;
  }
  bool reg(unsigned address, std::uint64_t value, bool adc = false) {
    if (address != 0x54 && !flush_image())
      return false;
    if (address >= r.size())
      return fail("Invalid GS register");
    r[address] = value;
    switch (address) {
    case 0:
      prim = (r[0x1a] & 1) ? value : (value & 7) | (r[0x1b] & ~7ULL);
      vertex_count = 0;
      strip_parity = 0;
      break;
    case 1:
      current.color = value;
      current.q = std::bit_cast<float>(std::uint32_t(value >> 32));
      break;
    case 2:
      current.s = std::bit_cast<float>(std::uint32_t(value));
      current.t = std::bit_cast<float>(std::uint32_t(value >> 32));
      break;
    case 3:
      current.u = float(value & 0x3fff) / 16;
      current.v = float((value >> 16) & 0x3fff) / 16;
      break;
    case 0xa:
      current.fog = float(bits(value, 56, 8));
      break;
    case 4:
      current.fog = float(bits(value, 56, 8));
      return kick(value & 0x00ffffffffffffffULL, adc);
    case 5:
      return kick(value, adc);
    case 0x0c:
      current.fog = float(bits(value, 56, 8));
      return kick(value & 0x00ffffffffffffffULL, true);
    case 0x0d:
      return kick(value, true);
    case 0x1a:
      prim = (value & 1) ? r[0] : (r[0] & 7) | (r[0x1b] & ~7ULL);
      break;
    case 0x1b:
      if (!(r[0x1a] & 1))
        prim = (prim & 7) | (value & ~7ULL);
      break;
    case 0x16:
    case 0x17: {
      // TEX2 replaces only TEX0's format/CLUT fields, preserving the buffer
      // base, width and texture dimensions established by TEX0.
      constexpr auto mask = (0x3fULL << 20) | (~0ULL << 37);
      auto &tex0 = r[6 + (address & 1)];
      tex0 = (tex0 & ~mask) | (value & mask);
      return texture_state(tex0);
    }
    case 6:
    case 7:
      automatic_mips(address - 6, value);
      return texture_state(value);
    case 0x3f:
      return backend.texture_flush() || fail(backend.error());
    case 0x53: {
      image.clear();
      image_expected = image_received = image_first = download_at = 0;
      fifo_begin = fifo_size = 0;
      transfer_blit = r[0x50];
      transfer_position = r[0x51];
      transfer_size = r[0x52];
      direction = value & 3;
      if (direction == 3)
        break;
      const auto psm = bits(transfer_blit, direction == 0 ? 56 : 24, 6);
      const auto count =
          bits(transfer_size, 0, 12) * bits(transfer_size, 32, 12);
      if (!upload_format(psm))
        return fail("Unsupported GS transfer PSM");
      if (!count) {
        direction = 3;
        break;
      }
      if (direction == 2) {
        if (!backend.move(transfer_blit, transfer_position, transfer_size))
          return fail(backend.error().empty() ? "GS backend rejected local copy"
                                              : backend.error());
        direction = 3;
      } else {
        image_expected = (count * transfer_bits(psm) + 7) / 8;
        if (direction == 0)
          image.reserve(image_capacity);
      }
      break;
    }
    case 0x54: {
      std::array<std::byte, 8> bytes{};
      for (unsigned i = 0; i < 8; ++i)
        bytes[i] = std::byte(value >> (i * 8));
      return image_input(bytes);
    }
    case 0x60: // SIGNAL/FINISH order includes all earlier rendering work.
      if (!backend.finish())
        return fail(backend.error());
      signal_label =
          (signal_label & ~std::uint64_t(std::uint32_t(value >> 32))) |
          (std::uint32_t(value) & std::uint32_t(value >> 32));
      events |= 1;
      break;
    case 0x61:
      if (!backend.finish())
        return fail(backend.error());
      events |= 2;
      break;
    case 0x62: {
      const auto mask = std::uint64_t(std::uint32_t(value >> 32)) << 32;
      signal_label = (signal_label & ~mask) | ((value << 32) & mask);
      break;
    }
    case 8:
    case 9:
    case 0x14:
    case 0x15:
    case 0x18:
    case 0x19:
    case 0x1c:
    case 0x22:
    case 0x34:
    case 0x35:
    case 0x36:
    case 0x37:
    case 0x3b:
    case 0x3d:
    case 0x40:
    case 0x41:
    case 0x42:
    case 0x43:
    case 0x44:
    case 0x45:
    case 0x46:
    case 0x47:
    case 0x48:
    case 0x49:
    case 0x4a:
    case 0x4b:
    case 0x4c:
    case 0x4d:
    case 0x4e:
    case 0x4f:
    case 0x50:
    case 0x51:
    case 0x52:
      break; // Valid state is checked when a draw/transfer consumes it.
    default:
      return fail("Unsupported GS register " + std::to_string(address));
    }
    return true;
  }
};
Core::Core(Backend &b) : impl_(std::make_unique<Impl>(b)) {}
Core::~Core() = default;
void Core::reset_gif() {
  auto &s = *impl_;
  s.parsers = {};
  s.parser_path = 3;
  s.loops = s.nregs = s.reg_index = s.flag = 0;
  s.reglist = 0;
  s.packed_q = 1;
}
bool Core::gif(std::span<const std::byte> data) { return gif(3, data); }
bool Core::gif(std::uint32_t path, std::span<const std::byte> data) {
  GS_SCOPE(profile_parse, parse);
  auto &s = *impl_;
  if (path < 1 || path > 3)
    return s.fail("Invalid GIF path");
  if (s.parser_path != path) {
    s.parsers[s.parser_path - 1] = {s.loops, s.nregs,   s.reg_index,
                                    s.flag,  s.reglist, s.packed_q};
    const auto &parser = s.parsers[path - 1];
    s.loops = parser.loops;
    s.nregs = parser.nregs;
    s.reg_index = parser.reg_index;
    s.flag = parser.flag;
    s.reglist = parser.reglist;
    s.packed_q = parser.q;
    s.parser_path = path;
  }
  if (s.failed)
    return false;
  if (s.bus_reverse)
    return s.fail("GIF input while GS BUSDIR is reversed");
  if (data.size() % 16)
    return s.fail("GIF input is not quadword aligned");
  for (std::size_t at = 0; at < data.size();) {
    const auto lo = read64(data.data() + at), hi = read64(data.data() + at + 8);
    if (!s.loops) {
      s.loops = lo & 0x7fff;
      s.nregs = bits(lo, 60, 4);
      if (!s.nregs)
        s.nregs = 16;
      s.flag = bits(lo, 58, 2);
      s.reglist = hi;
      s.reg_index = 0;
      s.packed_q = 1;
      if (s.flag == 0 && ((lo >> 46) & 1)) {
        if (!s.reg(0, bits(lo, 47, 11)))
          return false;
      }
      at += 16;
      continue;
    }
    if (s.flag >= 2) {
      if (!s.image_input(data.subspan(at, 16)))
        return false;
      --s.loops;
      at += 16;
      continue;
    }
    const unsigned per = s.flag == 1 ? 2 : 1;
    for (unsigned half = 0; half < per && s.loops; ++half) {
      const unsigned reg = bits(s.reglist, s.reg_index * 4, 4);
      const auto value = half ? hi : lo;
      if (s.flag == 1) {
        if (reg != 15 && !s.reg(reg, value))
          return false;
      } else if (reg == 14) {
        if (!s.reg(hi & 0xff, lo))
          return false;
      } else if (reg == 1) {
        const auto color = (lo & 255) | ((lo >> 24) & 0xff00) |
                           ((hi << 16) & 0xff0000) | ((hi >> 8) & 0xff000000);
        if (!s.reg(1,
                   color |
                       (std::uint64_t(std::bit_cast<std::uint32_t>(s.packed_q))
                        << 32)))
          return false;
      } else if (reg == 2) {
        s.packed_q = std::bit_cast<float>(std::uint32_t(hi));
        if (!s.reg(2, lo))
          return false;
      } else if (reg == 3) {
        if (!s.reg(3, (lo & 0x3fff) | ((lo >> 16) & 0x3fff0000)))
          return false;
      } else if (reg == 0xa) {
        if (!s.reg(0xa, ((hi >> 36) & 255) << 56))
          return false;
      } else if (reg == 4 || reg == 5 || reg == 12 || reg == 13) {
        // XYZF packs Z at bit36 and fog separately; XYZ packs full B32 Z.
        auto xyz = (lo & 0xffff) | ((lo >> 16) & 0xffff0000);
        xyz |=
            (reg == 4 || reg == 12 ? ((hi >> 4) & 0xffffff) : (hi & 0xffffffff))
            << 32;
        if (reg == 4 || reg == 12)
          xyz |= ((hi >> 36) & 255) << 56;
        if (!s.reg(reg, xyz, hi & (1ULL << 47)))
          return false;
      } else if (reg == 0) {
        if (!s.reg(0, lo & 0x7ff))
          return false;
      } else if (reg != 15)
        return s.fail("Unsupported packed GIF register " + std::to_string(reg));
      if (++s.reg_index == s.nregs) {
        s.reg_index = 0;
        --s.loops;
      }
    }
    at += 16;
  }
  return true;
}
bool Core::write(unsigned address, std::uint64_t value) {
  auto &s = *impl_;
  if (s.failed)
    return false;
  if (!s.flush_image())
    return false;
  switch (address) {
  case 0x12001040:
    if (value > 1)
      return s.fail("Invalid GS BUSDIR");
    s.bus_reverse = value;
    break;
  case 0x12000000:
    s.scan.pmode = value;
    break;
  case 0x12000010:
    s.scan.smode1 = value;
    break;
  case 0x12000020:
    s.scan.smode2 = value;
    break;
  case 0x12000070:
    s.scan.dispfb[0] = value;
    break;
  case 0x12000080:
    s.scan.display[0] = value;
    break;
  case 0x12000090:
    s.scan.dispfb[1] = value;
    break;
  case 0x120000a0:
    s.scan.display[1] = value;
    break;
  case 0x120000b0:
    s.scan.extbuf = value;
    break;
  case 0x120000c0:
    s.scan.extdata = value;
    break;
  case 0x120000d0:
    s.scan.extwrite = value & 1;
    s.feedback_suspended = false;
    break;
  case 0x120000e0:
    s.scan.bgcolor = value;
    break;
  case 0x12001000:
    // Complete accepted pixels before FLUSH/reset. A fragmented CT24 transfer
    // can contain complete pixels followed by a partial pixel in the same QW.
    if ((value & 0x300) && !s.flush_image())
      return false;
    if (value & 0x100) {
      if (!s.backend.finish())
        return s.fail(s.backend.error());
      s.feedback_suspended = true;
    }
    if (value & 0x200) {
      s.signal_label = 0;
      s.events = 0;
      s.r = {};
      s.r[0x1a] = 1;
      s.loops = s.vertex_count = s.strip_parity = 0;
      s.parsers = {};
      s.parser_path = 3;
      s.nregs = s.reg_index = s.flag = 0;
      s.reglist = 0;
      s.vertices = {};
      s.image.clear();
      s.image_expected = s.image_received = s.image_first = s.download_at = 0;
      s.direction = 3;
      s.transfer_blit = s.transfer_position = s.transfer_size = 0;
      s.bus_reverse = false;
      s.feedback_suspended = false;
      s.fifo_begin = s.fifo_size = 0;
      s.prim = 0;
      s.current = {};
      s.packed_q = 1;
      s.cbp = {};
      s.scan = {};
      return s.backend.reset() || s.fail(s.backend.error());
    }
    break;
  default:
    break;
  }
  return true;
}
bool Core::present(std::uint32_t field) {
  if (field > 1)
    return impl_->fail("Invalid GS scanout field");
  impl_->scan.field = field;
  auto scan = impl_->scan;
  if (impl_->feedback_suspended)
    scan.extwrite = 0;
  if (impl_->failed || !impl_->flush_image() || !impl_->backend.present(scan))
    return false;
  // Presentation completes its GPU work before this event can reach the
  // execution owner. DMA/command acceptance alone never publishes EXTWINT.
  if (scan.extwrite & 1)
    impl_->events |= 16;
  return true;
}
bool Core::finish() {
  return !impl_->failed && impl_->flush_image() && impl_->backend.finish();
}
bool Core::flush_draws() { return impl_->backend.flush_draws(); }
std::uint32_t Core::readable_bytes() const {
  const auto &s = *impl_;
  return !s.failed && s.bus_reverse && s.direction == 1
             ? ((s.image_expected + 15) & ~15u) - s.download_at
             : 0;
}
bool Core::read_fifo(std::span<std::byte> data) {
  auto &s = *impl_;
  if (data.empty())
    return !s.failed;
  if (!readable_bytes() || data.size() > readable_bytes() ||
      data.size() > 65536 || data.size() % 4)
    return s.fail("GS FIFO read without an active reversed transfer");
  while (!data.empty()) {
    if (s.download_at < s.fifo_begin ||
        s.download_at >= s.fifo_begin + s.fifo_size) {
      s.fifo_begin = s.download_at;
      s.fifo_size = std::min<std::uint32_t>(s.fifo.size(), readable_bytes());
      if (!s.backend.download(s.transfer_blit, s.transfer_position,
                              s.transfer_size, s.fifo_begin,
                              std::span(s.fifo).first(s.fifo_size)))
        return s.fail(s.backend.error().empty() ? "GS backend rejected readback"
                                                : s.backend.error());
    }
    const auto at = s.download_at - s.fifo_begin;
    const auto count = std::min<std::size_t>(data.size(), s.fifo_size - at);
    std::copy_n(s.fifo.data() + at, count, data.data());
    s.download_at += count;
    data = data.subspan(count);
  }
  if (s.download_at == ((s.image_expected + 15) & ~15u))
    s.direction = 3;
  return true;
}
const std::string &Core::error() const {
  return impl_->message.empty() ? impl_->backend.error() : impl_->message;
}
std::uint64_t Core::signal_label() const { return impl_->signal_label; }
std::uint32_t Core::take_events() { return std::exchange(impl_->events, 0); }
} // namespace reemotion::gs
