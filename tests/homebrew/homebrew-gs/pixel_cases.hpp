#pragma once
enum class PixelScenario : U32 { Solid, Texture, ZFail, Repeat };
struct PixelSpec {
  U32 psm, initial, source, test, flags, mask;
  PixelScenario scenario;
};
inline constexpr PixelSpec pixel_specs[]{
#define GS_PIXEL_CASE(name, psm, initial, source, test, flags, mask, scenario, \
                      color, z)                                                \
  {psm, initial, source, test, flags, mask, PixelScenario::scenario},
#include "pixel_cases.def"
#undef GS_PIXEL_CASE
};
inline void build_pixel(Packet &p, U32 index) {
  const auto &s = pixel_specs[index];
  const U32 context = (s.flags >> 3) & 1;
  p.image(s.psm == 1 ? 0 : s.psm, 0, 64, 64, s.initial);
  p.image(0x30, depth_base, 64, 64, 10);
  const bool texture = s.scenario == PixelScenario::Texture;
  if (texture)
    p.image(0, texture_base, 8, 8, s.source);
  for (U32 c = 0; c < 2; ++c) {
    p.ad(0x4c + c, (1ULL << 16) | (U64(s.psm) << 24) | (U64(s.mask) << 32));
    p.ad(0x4e + c, depth_base / 8192);
    p.ad(0x40 + c, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + c, 0);
    p.ad(0x47 + c, c == context ? s.test : 0);
    p.ad(0x42 + c, 0x44); // (Cs-Cd)*As/128+Cd.
    p.ad(0x4a + c, c == context ? (s.flags >> 2) & 1 : 0);
    p.ad(6 + c, texture_base / 256 | (1ULL << 14) | (3ULL << 26) |
                    (3ULL << 30) | (1ULL << 34) | (1ULL << 35));
    p.ad(0x14 + c, 1);
    p.ad(8 + c, 5);
  }
  p.ad(0x1a, 1);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0x49, (s.flags >> 1) & 1);
  p.ad(0, 6 | 256 | (context << 9) | ((s.flags & 1) ? 64 : 0) |
              (texture ? 16 : 0));
  p.ad(1, 0x3f80000000000000ULL | (texture ? 0x80808080 : s.source));
  p.ad(3, 0);
  p.sprite(s.scenario == PixelScenario::ZFail ? 9 : 20);
  if (s.scenario == PixelScenario::Repeat) {
    p.ad(1, 0x3f80000020010203ULL);
    p.sprite(21);
  }
  // Leave the external observer's extra row zero without altering tested
  // pixels.
  p.ad(0x49, 0);
  p.ad(0x4a + context, 0);
  p.ad(0x47 + context, 0);
  p.ad(0x40 + context, (63ULL << 16) | (64ULL << 48));
  p.ad(0, 6 | (context << 9));
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
