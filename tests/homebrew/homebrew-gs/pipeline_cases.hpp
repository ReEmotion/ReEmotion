#pragma once
enum class PipelineScenario : U32 {
  Fog0,
  Fog128,
  Fog255,
  FogOff,
  FogSprite,
  FogXyzf,
  FogPackedXyzf,
  FogPacked,
  FogReglist,
  FogTriangle,
  FogTexture,
  DitherGrid,
  DitherOff,
  Dither32,
  Dither24,
  ClampLow,
  WrapLow,
  ClampHigh,
  WrapHigh,
  ScanEven,
  ScanOdd,
  ScanContext,
  ScanFba,
  ScanDate,
  DitherTriangle,
  ClampLowTriangle,
  WrapLowTriangle,
  ClampHighTriangle,
  WrapHighTriangle
};
struct PipelineSpec {
  U32 psm;
  PipelineScenario scenario;
};
inline constexpr PipelineSpec pipeline_specs[]{
#define GS_PIPELINE_CASE(name, psm, scenario, color, z)                        \
  {psm, PipelineScenario::scenario},
#include "pipeline_cases.def"
#undef GS_PIPELINE_CASE
};
inline bool pipeline_scan(PipelineScenario k) {
  return k >= PipelineScenario::ScanEven && k <= PipelineScenario::ScanDate;
}
inline void build_pipeline(Packet &p, U32 index) {
  const auto s = pipeline_specs[index];
  const auto k = s.scenario;
  const bool fog = k <= PipelineScenario::FogTexture;
  const bool scan = pipeline_scan(k);
  const bool triangle = k == PipelineScenario::FogTriangle ||
                        k >= PipelineScenario::DitherTriangle;
  const U32 context = k == PipelineScenario::ScanContext ? 1 : 0;
  const U32 initial = s.psm == 2   ? 0x8886
                      : s.psm == 1 ? 0xab112233
                                   : 0x80112233;
  p.image(s.psm == 1 ? 0 : s.psm, 0, 64, 64, initial);
  p.image(0x30, depth_base, 64, 64, 10);
  const U32 source =
      fog    ? (k == PipelineScenario::FogTriangle ? 0x80808080 : 0x80c08040)
      : scan ? 0x40446688
      : k == PipelineScenario::ClampLow || k == PipelineScenario::WrapLow ||
              k == PipelineScenario::ClampLowTriangle ||
              k == PipelineScenario::WrapLowTriangle
          ? 0x80010101
      : k == PipelineScenario::ClampHigh || k == PipelineScenario::WrapHigh ||
              k == PipelineScenario::ClampHighTriangle ||
              k == PipelineScenario::WrapHighTriangle
          ? 0x80fefefe
          : 0x80817e7f;
  if (k == PipelineScenario::FogTexture)
    p.image(0, texture_base, 8, 8, source);
  for (U32 c = 0; c < 2; ++c) {
    p.ad(0x4c + c, (1ULL << 16) | (U64(s.psm) << 24));
    p.ad(0x4e + c, depth_base / 8192);
    p.ad(0x40 + c, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + c, 0);
    p.ad(0x47 + c, k == PipelineScenario::ScanDate ? 0x34000 : 0x30000);
    p.ad(0x42 + c, 0);
    p.ad(0x4a + c, k == PipelineScenario::ScanFba ? 1 : 0);
    p.ad(6 + c, texture_base / 256 | (1ULL << 14) | (3ULL << 26) |
                    (3ULL << 30) | (1ULL << 34) | (1ULL << 35));
    p.ad(8 + c, 5);
    p.ad(0x14 + c, 1);
  }
  p.ad(0x1a, 1);
  p.ad(0x49, 0);
  p.ad(0x22, scan ? (k == PipelineScenario::ScanOdd ? 3 : 2) : 0);
  p.ad(0x45, !fog && !scan && k != PipelineScenario::DitherOff ? 1 : 0);
  p.ad(0x44,
       0xcdef89abba98fedcULL); // Reserved nibble high bits deliberately set.
  p.ad(0x46, k == PipelineScenario::WrapLow ||
                     k == PipelineScenario::WrapHigh ||
                     k == PipelineScenario::WrapLowTriangle ||
                     k == PipelineScenario::WrapHighTriangle
                 ? 0
                 : 1);
  p.ad(0x3d, k == PipelineScenario::FogTriangle ? 0 : 0x102030);
  const U32 coefficient =
      k == PipelineScenario::Fog0 || k == PipelineScenario::FogOff        ? 0
      : k == PipelineScenario::Fog255 || k == PipelineScenario::FogSprite ? 255
                                                                          : 128;
  p.ad(0xa, U64(coefficient) << 56);
  p.ad(0, (triangle ? 3 : 6) | (context << 9) | 256 |
              (fog && k != PipelineScenario::FogOff ? 32 : 0) |
              (k == PipelineScenario::FogTexture ? 16 : 0));
  p.ad(1, 0x3f80000000000000ULL |
              (k == PipelineScenario::FogTexture ? 0x80808080 : source));
  p.ad(3, 0);
  if (k == PipelineScenario::FogPacked) {
    p.qword(1ULL | (1ULL << 60), 0xa);
    p.qword(0, 128ULL << 36);
    p.sprite(20);
  } else if (k == PipelineScenario::FogReglist) {
    p.qword(1ULL | (1ULL << 58) | (1ULL << 60), 0xa);
    p.qword(128ULL << 56, ~0ULL);
    p.sprite(20);
  } else if (k == PipelineScenario::FogPackedXyzf) {
    p.qword(2ULL | (1ULL << 60), 4);
    p.qword(0, (20ULL << 4) | (128ULL << 36));
    p.qword(1024 | (1024ULL << 32), (20ULL << 4) | (128ULL << 36));
  } else if (k == PipelineScenario::FogXyzf) {
    p.ad(4, (20ULL << 32) | (128ULL << 56));
    p.ad(4, 1024 | (1024ULL << 16) | (20ULL << 32) | (128ULL << 56));
  } else if (k == PipelineScenario::FogSprite) {
    p.xyz(0, 0, 20);
    p.ad(0xa, 0);
    p.xyz(64, 64, 20);
  } else if (k == PipelineScenario::FogTriangle) {
    p.ad(0xa, 0);
    p.xyz(0, 0, 20);
    p.ad(0xa, 128ULL << 56);
    p.xyz(128, 0, 20);
    p.ad(0xa, 0);
    p.xyz(0, 128, 20);
  } else if (triangle) {
    p.xyz(0, 0, 20);
    p.xyz(128, 0, 20);
    p.xyz(0, 128, 20);
  } else
    p.sprite(20);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x4a + context, 0);
  p.ad(0x47 + context, 0);
  p.ad(0x40 + context, (63ULL << 16) | (64ULL << 48));
  p.ad(0, 6 | (context << 9));
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline bool pipeline_masked(PipelineScenario k, U32 y) {
  return pipeline_scan(k) &&
         ((y & 1) == (k == PipelineScenario::ScanOdd ? 1u : 0u));
}
inline U32 pipeline_expected(U32 index, U32 x, U32 y) {
  const auto k = pipeline_specs[index].scenario;
  if (pipeline_scan(k))
    return k == PipelineScenario::ScanDate || pipeline_masked(k, y) ? 0x80112233
           : k == PipelineScenario::ScanFba                         ? 0xc0446688
                                            : 0x40446688;
  if (k == PipelineScenario::FogTriangle) {
    constexpr U32 ramp[]{
        0x80000000, 0x80010101, 0x80020202, 0x80030303, 0x80040404, 0x80050505,
        0x80060606, 0x80070707, 0x80080808, 0x80090909, 0x800a0a0a, 0x800b0b0b,
        0x800c0c0c, 0x800d0d0d, 0x800e0e0e, 0x800f0f0f, 0x80101010, 0x80111111,
        0x80121212, 0x80131313, 0x80141414, 0x80151515, 0x80161616, 0x80171717,
        0x80181818, 0x80191919, 0x801a1a1a, 0x801b1b1b, 0x801c1c1c, 0x801d1d1d,
        0x801e1e1e, 0x801f1f1f};
    return ramp[x / 2];
  }
  const U32 at = (y & 3) * 4 + (x & 3);
  if (k == PipelineScenario::DitherTriangle) {
    constexpr U32 values[]{0xbdef, 0xbdef, 0xbdef, 0xc1ef, 0xc1ef, 0xc1f0,
                           0xc210, 0xc210, 0xc210, 0xc210, 0xc1f0, 0xc1ef,
                           0xc1ef, 0xbdef, 0xbdef, 0xbdef};
    return values[at];
  }
  if (k == PipelineScenario::WrapLowTriangle) {
    constexpr U32 values[]{0xffff, 0xffff, 0xffff, 0x8000, 0x8000, 0x8000,
                           0x8000, 0x8000, 0x8000, 0x8000, 0x8000, 0x8000,
                           0x8000, 0xffff, 0xffff, 0xffff};
    return values[at];
  }
  if (k == PipelineScenario::WrapHighTriangle) {
    constexpr U32 values[]{0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
                           0x8000, 0x8000, 0x8000, 0x8000, 0xffff, 0xffff,
                           0xffff, 0xffff, 0xffff, 0xffff};
    return values[at];
  }
  return cases[first_kind(Kind::Pipeline) + index].color;
}
