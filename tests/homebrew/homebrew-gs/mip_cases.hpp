#pragma once
enum class MipScenario : U32 {
  Fixed,
  Min,
  MagPoint,
  MagLinear,
  MxlZero,
  KMin,
  KMax,
  Fst,
  StqFixed,
  Scale,
  Dynamic,
  DynamicK,
  Triangle,
  Strip,
  Fan,
  Line,
  Point,
  SpriteQ,
  Format,
  Mtba,
  MtbaNonrect,
  MtbaTex2,
  MtbaLate,
  MtbaTail,
  Context,
  Dirty,
  Alias,
  Evict,
  Wrap,
  RegionClamp,
  RegionRepeat,
  ZeroBw,
};
struct MipSpec {
  U32 psm;
  MipScenario scenario;
  U32 arg;
};
inline constexpr MipSpec mip_specs[]{
#define GS_MIP_CASE(name, psm, scenario, arg, color, z)                        \
  {psm, MipScenario::scenario, arg},
#include "mip_cases.def"
#undef GS_MIP_CASE
};
inline bool mip_indexed(U32 psm) {
  return psm == 0x13 || psm == 0x14 || psm == 0x1b || psm == 0x24 ||
         psm == 0x2c;
}
inline bool mip_half(U32 psm) {
  return psm == 2 || psm == 10 || psm == 0x32 || psm == 0x3a;
}
inline bool mip_auto(MipScenario k) {
  return k == MipScenario::Mtba || k == MipScenario::MtbaNonrect ||
         k == MipScenario::MtbaTex2 || k == MipScenario::MtbaLate ||
         k == MipScenario::MtbaTail;
}
inline bool mip_pattern(MipScenario k) {
  return k == MipScenario::Min || k == MipScenario::MagPoint ||
         k == MipScenario::MagLinear || k == MipScenario::MxlZero ||
         k == MipScenario::RegionClamp || k == MipScenario::RegionRepeat;
}
struct MipLayout {
  U32 base[7]{};
  U64 registers[2]{};
};
inline MipLayout mip_layout(MipSpec spec, U32 family = 0) {
  MipLayout result;
  for (U32 level = 0; level < 7; ++level) {
    result.base[level] =
        spec.scenario == MipScenario::Evict
            ? texture_base + (family * 7 + level) * 256
            : ((spec.scenario == MipScenario::Wrap ? 0x3fff00 : texture_base) +
               level * 65536) &
                  0x3fffff;
  }
  // Independent literal block tables for TW6; MTBA deliberately ignores TH.
  if (mip_auto(spec.scenario)) {
    constexpr U32 ct32[]{0x2040, 0x2050, 0x2054},
        ct16[]{0x2020, 0x2028, 0x202a}, t4[]{0x2008, 0x200a, 0x200b};
    for (U32 level = 1; level <= 3; ++level)
      result.base[level] = (spec.psm == 2      ? ct16[level - 1]
                            : spec.psm == 0x14 ? t4[level - 1]
                                               : ct32[level - 1]) *
                           256;
  }
  for (U32 level = 1; level < 7; ++level) {
    const U32 bw = spec.psm == 0x13 || spec.psm == 0x14 ? 2 : 1;
    result.registers[(level - 1) / 3] |=
        U64(result.base[level] / 256 | (bw << 14)) << (((level - 1) % 3) * 20);
  }
  return result;
}
inline void mip_palette(Packet &p) {
  p.image(0, palette_a, 16, 16, 0);
  p.ad(0x50, U64(palette_a / 256) << 32 | (1ULL << 48));
  p.ad(0x51, 0);
  p.ad(0x52, 8 | (1ULL << 32));
  p.ad(0x53, 0);
  p.qword(2ULL | (2ULL << 58) | (1ULL << 15), 0);
  for (U32 n = 0; n < 8; n += 4)
    p.qword(colors[n] | (U64(colors[n + 1]) << 32),
            colors[n + 2] | (U64(colors[n + 3]) << 32));
}
inline void build_mip(Packet &p, U32 index) {
  const auto spec = mip_specs[index];
  const auto k = spec.scenario;
  const bool evict = k == MipScenario::Evict, automatic = mip_auto(k),
             indexed = mip_indexed(spec.psm), pattern = mip_pattern(k);
  const U32 tw = evict ? 0 : 6, th = evict                           ? 0
                                     : k == MipScenario::MtbaNonrect ? 4
                                                                     : 6;
  const auto layout = mip_layout(spec);
  p.image(0, 0, 64, 64, 0);
  p.image(0x30, depth_base, 64, 64, 10);
  if (indexed)
    mip_palette(p);
  for (U32 family = 0; family < (evict ? 10u : 1u); ++family) {
    const auto source = mip_layout(spec, family);
    for (U32 level = 0; level < (k == MipScenario::ZeroBw ? 1u : 7u); ++level) {
      constexpr U32 halves[]{0x801f, 0x83e0, 0xfc00, 0x83ff,
                             0xfc1f, 0xffe0, 0xc210};
      const U32 w = tw > level ? 1u << (tw - level) : 1,
                h = th > level ? 1u << (th - level) : 1,
                value = k == MipScenario::ZeroBw ? 0x8000ff00
                        : evict && family == 9   ? 0x80ff0000
                        : indexed                ? level
                        : mip_half(spec.psm)     ? halves[level]
                                                 : colors[level];
      // Manual v6.0 section4.1.5 constrains upload RRW independently of
      // logical texture size. Tiny levels still use a legal padded transfer.
      const U32 alignment = spec.psm == 0 || spec.psm == 0x30 ? 2
                            : mip_half(spec.psm)              ? 4
                                                              : 8;
      const U32 upload_width = (w + alignment - 1) / alignment * alignment;
      p.image(spec.psm, source.base[level], upload_width, h, value, pattern);
    }
  }
  if (k == MipScenario::ZeroBw)
    p.image(0, texture_base, 64, 32, 0x800000ff);
  if (k == MipScenario::Context || k == MipScenario::MtbaTex2 ||
      k == MipScenario::MtbaLate)
    p.image(0, 0x270000, 32, 32, 0x80402010);
  U32 maximum = 6, minimum = 2, magnification = 0, l = 0,
      kfield = spec.arg * 16;
  bool lcm = true;
  bool stq = k == MipScenario::StqFixed || k == MipScenario::Scale ||
             k == MipScenario::Dynamic || k == MipScenario::DynamicK ||
             k == MipScenario::Triangle || k == MipScenario::Strip ||
             k == MipScenario::Fan || k == MipScenario::Line ||
             k == MipScenario::Point || k == MipScenario::SpriteQ;
  U32 q = 0x3f800000;
  if (k == MipScenario::Min || k == MipScenario::MagPoint ||
      k == MipScenario::MagLinear || k == MipScenario::MxlZero) {
    maximum = k == MipScenario::MxlZero ? 0 : 1;
    minimum = k == MipScenario::Min        ? spec.arg
              : k == MipScenario::MxlZero  ? 5
              : k == MipScenario::MagPoint ? 1
                                           : 0;
    magnification = k == MipScenario::MagLinear ? 1 : 0;
    kfield = k == MipScenario::Min ? 8 : k == MipScenario::MxlZero ? 96 : 0xff8;
  } else if (k == MipScenario::KMin || k == MipScenario::KMax)
    kfield = k == MipScenario::KMin ? 0x800 : 0x7ff;
  else if (k == MipScenario::Fst) {
    lcm = false;
    q = 0x3c800000;
  } else if (k == MipScenario::StqFixed)
    q = 0x3d800000;
  else if (k == MipScenario::Scale || k == MipScenario::DynamicK) {
    lcm = false;
    q = 0x3f000000;
    l = k == MipScenario::Scale ? spec.arg : 1;
    kfield = k == MipScenario::Scale ? 0 : 0xfe8;
  } else if (stq) {
    lcm = false;
    kfield = 0;
    q = k == MipScenario::Dynamic || k == MipScenario::Point ? 0x3e000000
                                                             : 0x3f800000;
  }
  if (k == MipScenario::ZeroBw) {
    maximum = 0;
    minimum = 0;
  }
  const U64 tex1 = U64(lcm) | (U64(maximum) << 2) | (U64(magnification) << 5) |
                   (U64(minimum) << 6) | (U64(automatic) << 9) |
                   (U64(l) << 19) | (U64(kfield) << 32);
  const U32 bw = k == MipScenario::ZeroBw               ? 0
                 : spec.psm == 0x13 || spec.psm == 0x14 ? 2
                                                        : 1;
  const U64 tex0 = layout.base[0] / 256 | (U64(bw) << 14) |
                   (U64(spec.psm) << 20) | (U64(tw) << 26) | (U64(th) << 30) |
                   (1ULL << 34) | (1ULL << 35) |
                   (indexed ? U64(palette_a / 256) << 37 | (1ULL << 61) : 0);
  const U64 alternate = (layout.registers[0] & ~0xfffffULL) | 0x6700;
  for (U32 c = 0; c < 2; ++c) {
    p.ad(0x4c + c, 1ULL << 16);
    p.ad(0x4e + c, depth_base / 8192);
    p.ad(0x40 + c, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + c, 0);
    p.ad(0x47 + c, 0x30000);
    p.ad(0x42 + c, 0x44);
    p.ad(0x4a + c, 0);
    p.ad(0x14 + c, k == MipScenario::MtbaLate ? tex1 & ~(1ULL << 9) : tex1);
    p.ad(0x34 + c,
         k == MipScenario::MtbaLate || (k == MipScenario::Context && c == 1)
             ? alternate
         : automatic ? 0
                     : layout.registers[0]);
    p.ad(0x36 + c, layout.registers[1]);
    p.ad(6 + c, tex0);
    p.ad(8 + c, k == MipScenario::RegionClamp ? 6 | (8ULL << 4) | (12ULL << 14)
                : k == MipScenario::RegionRepeat
                    ? 7 | (6ULL << 4) | (8ULL << 14)
                    : 5);
    if (k == MipScenario::MtbaLate)
      p.ad(0x14 + c, tex1);
  }
  if (k == MipScenario::MtbaTex2) {
    p.ad(0x34, alternate);
    p.ad(0x16, 0);
  }
  p.ad(0x1a, 1);
  p.ad(0x49, 0);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0x3b, 0x8000000080ULL);
  const auto attributes = [&](U32 qb) {
    p.ad(1, 0x80808080 | (U64(qb) << 32));
    p.ad(2, 0);
    p.ad(3, pattern ? 44 : k == MipScenario::ZeroBw ? 640ULL << 16 : 0);
  };
  const auto rect = [&](U32 left, U32 right, U32 context = 0) {
    p.ad(0, 6 | 16 | (stq ? 0 : 256) | (context << 9));
    attributes(k == MipScenario::SpriteQ ? 0x3d000000 : q);
    p.xyz(left, 0, 20);
    attributes(k == MipScenario::SpriteQ ? 0x3f000000 : q);
    p.xyz(right, 64, 20);
  };
  if (evict) {
    for (U32 family = 0; family < 10; ++family) {
      const auto source = mip_layout(spec, family);
      p.ad(0x34, source.registers[0]);
      p.ad(0x36, source.registers[1]);
      p.ad(6, (tex0 & ~0x3fffULL) | source.base[0] / 256);
      rect(0, 64);
    }
    p.ad(0x34, layout.registers[0]);
    p.ad(0x36, layout.registers[1]);
    p.ad(6, tex0);
    rect(0, 64);
  } else if (k == MipScenario::Triangle || k == MipScenario::Strip ||
             k == MipScenario::Fan || k == MipScenario::Line ||
             k == MipScenario::Point) {
    const U32 primitive = k == MipScenario::Triangle ? 3
                          : k == MipScenario::Strip  ? 4
                          : k == MipScenario::Fan    ? 5
                          : k == MipScenario::Line   ? 1
                                                     : 0;
    p.ad(0, primitive | 16);
    constexpr U32 triangle_x[]{0, 64, 64, 0, 64, 0},
        triangle_y[]{0, 0, 64, 0, 64, 64}, strip_x[]{0, 64, 0, 64},
        strip_y[]{0, 0, 64, 64}, fan_x[]{0, 64, 64, 0}, fan_y[]{0, 0, 64, 64};
    const U32 count = k == MipScenario::Triangle ? 6
                      : k == MipScenario::Line   ? 2
                      : k == MipScenario::Point  ? 1
                                                 : 4;
    for (U32 n = 0; n < count; ++n) {
      const U32 x = k == MipScenario::Triangle ? triangle_x[n]
                    : k == MipScenario::Strip  ? strip_x[n]
                    : k == MipScenario::Fan    ? fan_x[n]
                    : k == MipScenario::Line   ? n * 64
                                               : 8,
                y = k == MipScenario::Triangle ? triangle_y[n]
                    : k == MipScenario::Strip  ? strip_y[n]
                    : k == MipScenario::Fan    ? fan_y[n]
                                               : 8;
      attributes(k == MipScenario::Point ? q : x ? 0x3f000000 : 0x3f800000);
      p.xyz(x, y, 20);
    }
  } else if (k == MipScenario::Context) {
    rect(0, 32);
    rect(32, 64, 1);
  } else {
    rect(0, 64);
    if (k == MipScenario::Dirty) {
      p.image(0, layout.base[3], 8, 8, 0x80ff0000);
      rect(32, 64);
    } else if (k == MipScenario::Alias) {
      p.ad(0x4c, layout.base[3] / 8192 | (1ULL << 16));
      p.ad(0x47, 0);
      p.ad(0, 6);
      p.ad(1, 0x3f80000080ff0000ULL);
      p.xyz(0, 0, 0);
      p.xyz(8, 8, 0);
      p.ad(0x4c, 1ULL << 16);
      p.ad(0x47, 0x30000);
      rect(0, 64);
    }
  }
  p.ad(0x4c, 1ULL << 16);
  p.ad(0x47, 0);
  p.ad(0x4e, depth_base / 8192 | (1ULL << 32));
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline U32 mip_expected(U32 index, U32 x, U32 y, U32 literal) {
  const auto k = mip_specs[index].scenario;
  if (k == MipScenario::Triangle || k == MipScenario::Strip ||
      k == MipScenario::Fan || k == MipScenario::Line) {
    if (k == MipScenario::Line && y != 8)
      return 0;
    // Q=1-x/128. The nearest-level boundary lies strictly between37 and38.
    return x < 38 ? 0x800000ff : 0x8000ff00;
  }
  if (k == MipScenario::Point)
    return x == 8 && y == 8 ? literal : 0;
  if (k == MipScenario::Context && x >= 32)
    return 0x80402010;
  if (k == MipScenario::Dirty && x >= 32)
    return 0x80ff0000;
  return literal;
}
inline U32 mip_expected_z(U32 index, U32 x, U32 y) {
  const auto k = mip_specs[index].scenario;
  return (k == MipScenario::Line && y != 8) ||
                 (k == MipScenario::Point && (x != 8 || y != 8))
             ? 10
             : 20;
}
