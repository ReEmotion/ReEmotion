#pragma once
enum class BoundaryScenario : U32 {
  Clamp,
  Repeat,
  NominalRepeat,
  NominalClamp,
  Stq,
  Linear,
  MipClamp,
  MipRepeat,
  Wrap,
  Context,
  Indexed
};
struct BoundarySpec {
  BoundaryScenario scenario;
  U32 arg;
};
inline constexpr BoundarySpec boundary_specs[]{
#define GS_BOUNDARY_CASE(name, scenario, arg, color)                           \
  {BoundaryScenario::scenario, arg},
#include "boundary_cases.def"
#undef GS_BOUNDARY_CASE
};
inline void boundary_texture(Packet &p, U32 base, U32 width, U32 level) {
  p.ad(0x50, (U64(base / 256) << 32) | (1ULL << 48));
  p.ad(0x51, 0);
  p.ad(0x52, width | (U64(width) << 32));
  p.ad(0x53, 0);
  p.qword(U64(width * width / 4) | (2ULL << 58) | (1ULL << 15), 0);
  for (U32 at = 0; at < width * width; at += 4) {
    U64 words[2]{};
    for (U32 n = 0; n < 4; ++n) {
      const U32 q = at + n, value = 0x80000000 | (level << 20) |
                                    ((q / width) << 8) | q % width;
      words[n / 2] |= U64(value) << ((n % 2) * 32);
    }
    p.qword(words[0], words[1]);
  }
}
inline void build_boundary(Packet &p, U32 index) {
  const auto s = boundary_specs[index];
  const auto k = s.scenario;
  const bool indexed = k == BoundaryScenario::Indexed,
             mip = k == BoundaryScenario::MipClamp ||
                   k == BoundaryScenario::MipRepeat,
             stq = k == BoundaryScenario::Stq ||
                   (k == BoundaryScenario::Linear && s.arg);
  const U32 base = k == BoundaryScenario::Wrap ? 0x3fff00 : texture_base;
  p.image(0, 0, 64, 64, 0);
  p.image(0x30, depth_base, 64, 64, 10);
  if (indexed) {
    mip_palette(p);
    p.image(s.arg, base, 8, 8, 3);
  } else
    boundary_texture(p, base, k == BoundaryScenario::Wrap ? 16 : 8, 0);
  if (mip)
    boundary_texture(p, base + 65536, 8, 1);
  U64 clamp = 2 | (2ULL << 2) | (4ULL << 4) | (6ULL << 14) | (4ULL << 24) |
              (6ULL << 34);
  if (k == BoundaryScenario::Repeat || k == BoundaryScenario::MipRepeat)
    clamp = 3 | (3ULL << 2) | (2ULL << 4) | (4ULL << 14) | (2ULL << 24) |
            (4ULL << 34);
  if (k == BoundaryScenario::NominalRepeat)
    clamp = 0;
  if (k == BoundaryScenario::NominalClamp)
    clamp = 5;
  if (k == BoundaryScenario::Wrap)
    clamp = 2 | (2ULL << 2) | (14ULL << 4) | (14ULL << 14) | (14ULL << 24) |
            (14ULL << 34);
  if (indexed)
    clamp = 2 | (2ULL << 2) | (6ULL << 4) | (6ULL << 14) | (6ULL << 24) |
            (6ULL << 34);
  const U32 tbw = indexed && (s.arg == 0x13 || s.arg == 0x14) ? 2 : 1;
  const U64 tex0 = base / 256 | (U64(tbw) << 14) |
                   (U64(indexed ? s.arg : 0) << 20) | (2ULL << 26) |
                   (2ULL << 30) | (1ULL << 34) | (1ULL << 35) |
                   (indexed ? (U64(palette_a / 256) << 37) | (1ULL << 61) : 0);
  for (U32 context = 0; context < 2; ++context) {
    p.ad(0x4c + context, 1ULL << 16);
    p.ad(0x4e + context, depth_base / 8192);
    p.ad(0x40 + context, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + context, 0);
    p.ad(0x47 + context, 0x30000);
    p.ad(0x42 + context, 0x44);
    p.ad(0x4a + context, 0);
    p.ad(0x14 + context, mip ? 1 | (1ULL << 2) | (2ULL << 6) | (16ULL << 32)
                         : k == BoundaryScenario::Linear ? 1 | (1ULL << 5)
                                                         : 1);
    p.ad(0x34 + context, (base + 65536) / 256 | (1ULL << 14));
    p.ad(0x36 + context, 0);
    p.ad(6 + context, tex0);
    p.ad(8 + context, k == BoundaryScenario::Context && context
                          ? 2 | (2ULL << 2) | (6ULL << 4) | (6ULL << 14) |
                                (6ULL << 24) | (6ULL << 34)
                          : clamp);
  }
  p.ad(0x1a, 1);
  p.ad(0x49, 0);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0x3b, 0x8000000080ULL);
  U32 coordinate = k == BoundaryScenario::Stq      ? 80
                   : k == BoundaryScenario::Linear ? 84
                   : k == BoundaryScenario::NominalRepeat ||
                           k == BoundaryScenario::NominalClamp ||
                           k == BoundaryScenario::MipRepeat ||
                           (s.arg && !indexed)
                       ? 112
                   : k == BoundaryScenario::Repeat ? 80
                                                   : 0;
  const auto rect = [&](U32 left, U32 right, U32 context) {
    p.ad(0, 6 | 16 | (stq ? 0 : 256) | (context << 9));
    p.ad(1, 0x3f80000080808080ULL);
    p.ad(3, coordinate | (U64(coordinate) << 16));
    if (stq)
      p.ad(2, k == BoundaryScenario::Linear ? 0x3fa800003fa80000ULL
                                            : 0x3fa000003fa00000ULL);
    p.xyz(left, 0, 20);
    p.xyz(right, 64, 20);
  };
  rect(0, k == BoundaryScenario::Context ? 32 : 64, 0);
  if (k == BoundaryScenario::Context)
    rect(32, 64, 1);
  p.ad(0x47, 0);
  p.ad(0x4e, depth_base / 8192 | (1ULL << 32));
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline U32 boundary_color(U32 index, U32 x, U32) {
  if (boundary_specs[index].scenario == BoundaryScenario::Context && x >= 32)
    return 0x80000606;
  return cases[first_kind(Kind::Boundary) + index].color;
}
