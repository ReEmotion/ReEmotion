#pragma once
enum class ScanScenario : U32 {
  Enable,
  SourceAlpha,
  Alpha,
  Controls,
  Format,
  Field,
  Frame,
  FieldToFrame,
  History,
  ModeHistory,
  Convert,
  Out2,
  Subpixel,
  Sample,
  WrapDest,
  ZeroPitch,
  Overlap,
  RenderAlias,
  UploadAlias,
  Stop,
  Pal,
  BgPal,
  HMag,
  VMag
};
struct ScanSpec {
  ScanScenario scenario;
  U32 arg;
};
inline constexpr ScanSpec scan_specs[]{
#define GS_SCAN_CASE(name, scenario, arg, color, z)                            \
  {ScanScenario::scenario, arg},
#include "scan_cases.def"
#undef GS_SCAN_CASE
};
// Controlled test wire record: little-endian II15Q, without host padding.
struct ScanStep {
  U32 end_bytes{}, fields{};
  U64 priv[15]{};
};
static_assert(sizeof(ScanStep) == 128);
struct ScanScript {
  ScanStep steps[3]{};
  U32 count{};
};
inline bool scan_interlaced(ScanScenario k) {
  return k == ScanScenario::Field || k == ScanScenario::Frame ||
         k == ScanScenario::FieldToFrame || k == ScanScenario::History ||
         k == ScanScenario::ModeHistory || k == ScanScenario::BgPal;
}
inline U32 scan_source(ScanSpec spec, U32 circuit, U32 x, U32 y) {
  const auto k = spec.scenario;
  if (circuit) {
    if (k == ScanScenario::Out2)
      return 0x40201030;
    if (k == ScanScenario::HMag)
      return colors[x & 7];
    if (k == ScanScenario::VMag)
      return colors[y & 7];
    return 0x80ff0000;
  }
  if (k == ScanScenario::Format) {
    if ((spec.arg & 255) == 0x12) {
      constexpr U32 packed[]{0x5511, 0x22aa, 0x6644};
      return packed[x % 3];
    }
    if ((spec.arg & 255) == 2 || (spec.arg & 255) == 10)
      return spec.arg & 256 ? 0x001f : 0x801f;
    return 0x60c08040;
  }
  if (k == ScanScenario::Convert || k == ScanScenario::Out2)
    return 0x60c08040;
  if (k == ScanScenario::SourceAlpha)
    return (spec.arg << 24) | 255;
  if (k == ScanScenario::Enable || k == ScanScenario::Alpha ||
      k == ScanScenario::Controls)
    return 0x400000ff;
  if (k == ScanScenario::History || k == ScanScenario::ModeHistory)
    return 0x80ff0000;
  if (k == ScanScenario::Field || k == ScanScenario::Frame ||
      k == ScanScenario::FieldToFrame)
    return colors[y & 7];
  if (k == ScanScenario::Sample)
    return colors[(x + y) & 7];
  if (k == ScanScenario::Overlap)
    return colors[x & 7];
  if (k == ScanScenario::ZeroPitch)
    return y < 32 ? 0x800000ff : 0x80ff0000;
  if (k == ScanScenario::WrapDest)
    return 0x8000ffff;
  return 0x800000ff;
}
inline void scan_upload(Packet &p, ScanSpec spec, U32 circuit, U32 psm,
                        U32 width, U32 height, U32 y = 0, bool replace = false,
                        U32 replacement = 0) {
  const U32 base = circuit ? 0x300000 : 0x200000;
  const U32 bits = psm == 1 ? 24 : psm == 2 || psm == 10 ? 16 : 32;
  p.ad(0x50,
       U64(base / 256) << 32 | U64((width + 63) / 64) << 48 | U64(psm) << 56);
  p.ad(0x51, U64(y) << 48);
  p.ad(0x52, width | (U64(height) << 32));
  p.ad(0x53, 0);
  const U32 bytes = width * height * (bits / 8), qwords = (bytes + 15) / 16;
  p.qword(qwords | (2ULL << 58) | (1ULL << 15), 0);
  for (U32 at = 0; at < qwords * 16; at += 16) {
    U64 words[2]{};
    for (U32 n = 0; n < 16 && at + n < bytes; ++n) {
      const U32 pixel = (at + n) / (bits / 8);
      const U32 value =
          replace ? replacement
                  : scan_source(spec, circuit, pixel % width, pixel / width);
      words[n / 8] |= U64((value >> (((at + n) % (bits / 8)) * 8)) & 255)
                      << ((n & 7) * 8);
    }
    p.qword(words[0], words[1]);
  }
}
inline U64 scan_display(U32 dx, U32 dy, U32 clocks = 256, U32 lines = 64,
                        U32 magh = 3, U32 magv = 0) {
  return dx | (U64(dy) << 12) | (U64(magh) << 23) | (U64(magv) << 27) |
         (U64(clocks - 1) << 32) | (U64(lines - 1) << 44);
}
inline ScanStep scan_registers(ScanSpec spec) {
  ScanStep s;
  const auto k = spec.scenario;
  const bool interlaced = scan_interlaced(k),
             pal = k == ScanScenario::Pal || k == ScanScenario::BgPal;
  const U32 dx = pal ? 676 : 642, dy = (pal ? 36 : 25) * (interlaced ? 2 : 1);
  s.fields = k == ScanScenario::Overlap || k == ScanScenario::Stop ? 1 : 2;
  s.priv[0] = 1 | 32 | (255ULL << 8);
  s.priv[1] = U64(pal ? 3 : 2) << 13;
  s.priv[2] = interlaced ? (k == ScanScenario::Frame ? 3 : 1) : 0;
  // Explicit functional field-phase input. The pinned reference also checks
  // the low VFP bit before enabling its host deinterlacer. Other analog CRT
  // timing fields are outside this controlled virtual-raster test.
  s.priv[6] = interlaced ? 1 : 0;
  s.priv[7] = (0x200000 / 8192) | (1ULL << 9);
  s.priv[8] = scan_display(dx, dy);
  s.priv[9] = (0x300000 / 8192) | (1ULL << 9);
  s.priv[10] = s.priv[8];
  s.priv[11] = (1ULL << 14) | (1ULL << 22);
  s.priv[12] =
      dx | (U64(dy) << 12) | (3ULL << 23) | (63ULL << 32) | (63ULL << 44);
  s.priv[13] = 1;
  s.priv[14] = 0x00ff00;
  if (k == ScanScenario::Enable)
    s.priv[0] = spec.arg == 2 ? 2 | 64 : spec.arg;
  if (k == ScanScenario::SourceAlpha)
    s.priv[0] = 3;
  if (k == ScanScenario::Alpha)
    s.priv[0] = 3 | 32 | (U64(spec.arg) << 8);
  if (k == ScanScenario::Controls)
    s.priv[0] = 3 | ((spec.arg & 1) ? 32 : 0) | ((spec.arg & 2) ? 64 : 0) |
                ((spec.arg & 4) ? 128 : 0) | (64ULL << 8);
  if (k == ScanScenario::Format) {
    const U32 psm = spec.arg & 255;
    s.priv[7] =
        (0x200000 / 8192) | (U64(psm == 0x12 ? 2 : 1) << 9) | (U64(psm) << 15);
  }
  if (interlaced && k != ScanScenario::BgPal) {
    s.priv[12] = (s.priv[12] & ~(0x7ffULL << 44)) | (31ULL << 44);
    if (k != ScanScenario::FieldToFrame)
      s.priv[11] &= ~(1ULL << 22);
  }
  if (k == ScanScenario::Convert)
    s.priv[11] |= (U64(spec.arg / 4) << 23) | (U64(spec.arg % 4) << 25);
  if (k == ScanScenario::Out2) {
    s.priv[0] = 3 | 32 | 128 | (255ULL << 8);
    s.priv[11] |= 1ULL << 20;
  }
  if (k == ScanScenario::Subpixel || k == ScanScenario::HMag ||
      k == ScanScenario::VMag) {
    s.priv[0] = 3 | 32;
    if (k == ScanScenario::Subpixel) {
      s.priv[10] = scan_display(dx + 2, dy);
      s.priv[12] &= ~(15ULL << 23);
    }
    if (k == ScanScenario::HMag)
      s.priv[10] = scan_display(dx + 8, dy, 512, 64, 7);
    if (k == ScanScenario::VMag)
      s.priv[10] = scan_display(dx, dy + 2, 256, 128, 3, 1);
  }
  if (k == ScanScenario::Sample)
    s.priv[12] = (dx + 4) | (U64(dy + 1) << 12) | (7ULL << 23) | (1ULL << 27) |
                 (63ULL << 32) | (63ULL << 44);
  if (k == ScanScenario::WrapDest)
    s.priv[11] |= 0x3fff;
  if (k == ScanScenario::ZeroPitch)
    s.priv[11] &= ~(63ULL << 14);
  if (k == ScanScenario::Overlap) {
    s.priv[11] |= 0x2000 | (1ULL << 32);
    s.priv[12] = (s.priv[12] & ~(0xfffULL << 32)) | (62ULL << 32);
  }
  if (k == ScanScenario::BgPal)
    s.priv[0] = 0;
  return s;
}
inline void scan_clear(Packet &p) {
  p.ad(0x4c, 1ULL << 16);
  p.ad(0x4e, depth_base / 8192 | (1ULL << 32));
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0x18, 0);
  p.ad(0x47, 0);
  p.ad(0x42, 0x44);
  p.ad(0x4a, 0);
  p.ad(0x49, 0);
  p.ad(0x45, 0);
  p.ad(0x22, 0);
  p.ad(0x1a, 1);
  p.ad(0x46, 1);
  p.ad(0, 6);
  p.ad(1, 0x80112233);
  p.sprite(0);
  // A real complete source observation outside the 64x64 oracle.
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
}
inline U32 scan_download_base(U32 local) {
  const auto k = scan_specs[local].scenario;
  return k == ScanScenario::WrapDest  ? 0x3fff00
         : k == ScanScenario::Overlap ? 0x200000
                                      : 0;
}
inline void build_scan(Packet &p, U32 local, ScanScript &script) {
  const auto spec = scan_specs[local];
  const auto k = spec.scenario;
  scan_clear(p);
  p.image(0x30, depth_base, 64, 64, 10);
  const U32 psm = k == ScanScenario::Format ? spec.arg & 255 : 0;
  scan_upload(p, spec, 0, psm == 0x12 ? 2 : psm, psm == 0x12 ? 96 : 64, 64);
  scan_upload(p, spec, 1, 0, 64, 64);
  script.count = 1;
  script.steps[0] = scan_registers(spec);
  script.steps[0].end_bytes = p.size * 16;
  if (k == ScanScenario::Overlap) {
    script.count = 2;
    script.steps[1] = script.steps[0];
    script.steps[0].priv[13] = 0;
  }
  if (k == ScanScenario::History || k == ScanScenario::ModeHistory ||
      k == ScanScenario::Stop) {
    scan_upload(p, spec, 0, 0, 64, 2, 0, true,
                k == ScanScenario::Stop ? 0x80ff0000 : 0x800000ff);
    script.count = 2;
    script.steps[1] = script.steps[0];
    script.steps[1].end_bytes = p.size * 16;
    script.steps[1].fields = 1;
    if (k == ScanScenario::Stop)
      script.steps[1].priv[13] = 0;
    if (k == ScanScenario::ModeHistory)
      script.steps[1].priv[2] = 3;
  }
  if (k == ScanScenario::RenderAlias) {
    p.ad(0x40, (63ULL << 16) | (63ULL << 48));
    p.ad(0, 6 | 64);
    p.ad(1, 0x40ff0000);
    p.sprite(0);
  }
  if (k == ScanScenario::UploadAlias) {
    p.ad(0x50, (1ULL << 48) | (1ULL << 56));
    p.ad(0x51, 0);
    p.ad(0x52, 8 | (1ULL << 32));
    p.ad(0x53, 0);
    p.qword(2 | (2ULL << 58) | (1ULL << 15), 0);
    p.qword(0xff0000ff0000ff00ULL, 0x0000ff0000ff0000ULL);
    p.qword(0x00ff0000ff0000ffULL, 0);
  }
  p.ad(0x50, scan_download_base(local) / 256 | (1ULL << 16));
  p.ad(0x51, 0);
  p.ad(0x52, 16 | (6ULL << 32));
  p.ad(0x53, 1);
  p.ad(0x61, 0);
}
inline U32 scan_expected(U32 local, U32 x, U32 y) {
  const auto spec = scan_specs[local];
  const auto k = spec.scenario;
  if (k == ScanScenario::Format && (spec.arg & 255) == 0x12)
    return x & 1 ? 0x80664422 : 0x80aa5511;
  if (k == ScanScenario::Field)
    return colors[y & 7];
  if (k == ScanScenario::Frame)
    return colors[(y / 2) & 7];
  if (k == ScanScenario::FieldToFrame)
    return y < 32 ? colors[(y * 2) & 7] : 0x80112233;
  if (k == ScanScenario::History)
    return y == 1 ? 0x800000ff : 0x80ff0000;
  if (k == ScanScenario::ModeHistory)
    return y == 1 || y == 3 ? 0x800000ff : 0x80ff0000;
  if (k == ScanScenario::Subpixel)
    return x < 2 ? 0x8000ff00 : 0x80ff0000;
  if (k == ScanScenario::Sample) {
    constexpr U32 sampled[]{0x80ff0000, 0x80ff00ff, 0x80808080, 0x800000ff};
    return x < 32 && y < 32 ? sampled[(x + y) & 3] : 0x0000ff00;
  }
  if (k == ScanScenario::WrapDest)
    return x >= 56 && y >= 56 ? 0x80112233 : 0x8000ffff;
  if (k == ScanScenario::ZeroPitch)
    return y < 32 ? 0x80ff0000 : 0x80112233;
  if (k == ScanScenario::UploadAlias)
    return !y && x < 8 ? 0x8000ff00 : 0x800000ff;
  if (k == ScanScenario::HMag)
    return x < 2 ? 0x8000ff00 : colors[((x - 2) / 2) & 7];
  if (k == ScanScenario::VMag)
    return y < 2 ? 0x8000ff00 : colors[((y - 2) / 2) & 7];
  return cases[first_kind(Kind::Scan) + local].color;
}
inline U32 scan_fifo_word(U32 local, U32 word) {
  const auto k = scan_specs[local].scenario;
  if (k == ScanScenario::WrapDest)
    return 0x8000ffff;
  if (k == ScanScenario::Overlap)
    return colors[((word % 16 ? word % 16 - 1 : 0)) & 7];
  return scan_expected(local, word % 16, word / 16);
}
inline U32 scan_image_width(U32 local) {
  const auto k = scan_specs[local].scenario;
  return (k == ScanScenario::Enable && scan_specs[local].arg == 0) ||
                 k == ScanScenario::BgPal
             ? 640
         : k == ScanScenario::HMag     ? 130
         : k == ScanScenario::Subpixel ? 65
                                       : 64;
}
inline U32 scan_image_height(U32 local) {
  const auto k = scan_specs[local].scenario;
  return k == ScanScenario::Enable && scan_specs[local].arg == 0 ? 224
         : k == ScanScenario::BgPal                              ? 512
         : k == ScanScenario::VMag                               ? 130
                                                                 : 64;
}
inline U32 scan_image_pixel(U32 local, U32 x, U32 y) {
  const auto spec = scan_specs[local];
  const auto k = spec.scenario;
  U32 color;
  if (k == ScanScenario::Convert || k == ScanScenario::Out2)
    color = 0x00c08040;
  else if (k == ScanScenario::FieldToFrame)
    color = colors[y & 7];
  else if (k == ScanScenario::ModeHistory)
    color = !(y & 1) ? 0x00ff00 : y <= 3 ? 0x0000ff : 0xff0000;
  else if (k == ScanScenario::Subpixel)
    color = x < 64 ? 0xff0000 : 0x00ff00;
  else if (k == ScanScenario::Sample)
    color = colors[(x + y) & 7];
  else if (k == ScanScenario::WrapDest)
    color = 0x00ffff;
  else if (k == ScanScenario::ZeroPitch)
    color = y < 32 ? 0x0000ff : 0xff0000;
  else if (k == ScanScenario::Overlap)
    color = colors[x & 7];
  else if (k == ScanScenario::RenderAlias || k == ScanScenario::UploadAlias)
    color = 0x0000ff;
  else if (k == ScanScenario::Stop)
    color = y < 2 ? 0xff0000 : 0x0000ff;
  else if (k == ScanScenario::HMag)
    color = x < 2 ? 0x00ff00 : colors[((x - 2) / 2) & 7];
  else if (k == ScanScenario::VMag)
    color = y < 2 ? 0x00ff00 : colors[((y - 2) / 2) & 7];
  else
    color = scan_expected(local, x, y);
  return color | 0xff000000;
}
