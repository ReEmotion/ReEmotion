#pragma once
// Included inside gs_cases after Packet. Payload construction is independent of
// the host GS helpers; literal pixel oracles are kept separately below.
enum class ClutScenario : U32 {
  Grid,
  Simple,
  Csa8,
  Window16,
  Keep,
  Reload,
  Cond0,
  Cond1,
  Diff0,
  Diff1,
  Always0,
  Always1,
  Tex2,
  Flush,
  Partial,
  Shared,
  SharedCbp,
  DirtyLoad,
  DirtyKeep,
  Bilinear,
  Stq,
  AlphaKeep,
  AlphaZ,
  Tcc,
  Modulate,
  Alpha0,
  Alpha1,
  Aem,
  AemZero,
  Canary,
  IndexUpdate
};
struct ClutSpec {
  U32 psm, cpsm, csm, csa;
  ClutScenario scenario;
};
inline constexpr ClutSpec clut_specs[]{
#define GS_CLUT_CASE(name, psm, cpsm, csm, csa, scenario, color, z)            \
  {psm, cpsm, csm, csa, ClutScenario::scenario},
#include "clut_cases.def"
#undef GS_CLUT_CASE
};
inline constexpr U32 clut_count = sizeof(clut_specs) / sizeof(clut_specs[0]);
inline constexpr U32 clut_first = first_kind(Kind::Clut);
inline constexpr U32 palette_a = 0x300000, palette_b = 0x320000;
inline bool clut_eight(U32 psm) { return psm == 0x13 || psm == 0x1b; }
inline U32 clut_palette_pixel(const ClutSpec &s, U32 i, bool green) {
  if (green)
    return s.cpsm == 0 ? 0x8000ff00 : 0x83e0;
  if (s.scenario == ClutScenario::Grid || s.scenario == ClutScenario::Csa8 ||
      s.scenario == ClutScenario::Window16) {
    if (s.cpsm == 0)
      return 0x80000000 | i | ((i ^ 0x5a) << 8) | ((255 - i) << 16);
    return 0x8000 | (i & 31) | (((i >> 3) & 31) << 5) |
           ((((i >> 6) * 8 + (i & 7)) & 31) << 10);
  }
  if (s.scenario == ClutScenario::Bilinear) {
    constexpr U32 values[]{0x80000080, 0x80008000, 0x80800000, 0x80808080};
    return values[i & 3];
  }
  if (s.scenario == ClutScenario::AlphaKeep ||
      s.scenario == ClutScenario::AlphaZ)
    return 0x000000ff;
  if (s.scenario == ClutScenario::Modulate)
    return 0x80000080;
  if (s.scenario == ClutScenario::Alpha0)
    return 0x4104;
  if (s.scenario == ClutScenario::Alpha1)
    return 0xc104;
  if (s.scenario == ClutScenario::Aem)
    return 0x8000;
  if (s.scenario == ClutScenario::AemZero)
    return 0;
  if (s.scenario == ClutScenario::IndexUpdate && i == 7)
    return 0x8000ff00;
  return s.cpsm == 0 ? 0x800000ff : 0xc104;
}
inline void clut_upload(Packet &p, const ClutSpec &s, U32 base, bool palette,
                        bool green = false, U32 index_value = 3) {
  const bool grid = !palette && s.scenario == ClutScenario::Grid;
  const U32 psm = palette ? s.cpsm : s.psm;
  const U32 bits = palette ? (s.cpsm == 0 ? 32 : 16) : clut_eight(psm) ? 8 : 4;
  const U32 w = palette ? (s.csm ? 512 : 16) : grid ? 128 : 8;
  const U32 h = palette ? (s.csm ? 2 : 16) : grid ? 192 : 8;
  const U32 pitch = palette                              ? (s.csm ? 512 : 64)
                    : psm == 0x13 || psm == 0x14 || grid ? 128
                                                         : 64;
  p.ad(0x50, U64(base / 256) << 32 | U64(pitch / 64) << 48 | U64(psm) << 56);
  p.ad(0x51, 0);
  p.ad(0x52, w | U64(h) << 32);
  p.ad(0x53, 0);
  const U32 bytes = (w * h * bits + 7) / 8;
  p.qword(U64((bytes + 15) / 16) | (2ULL << 58) | (1ULL << 15), 0);
  constexpr U32 indices[]{0,  1,  7,   8,   15,  16,  31,  32,
                          63, 64, 127, 128, 191, 240, 254, 255};
  for (U32 offset = 0; offset < bytes; offset += 16) {
    U64 part[2]{};
    for (U32 n = 0; n < 16 && offset + n < bytes; ++n) {
      U32 byte = 0;
      const U32 per_byte = bits == 4 ? 2 : 1;
      for (U32 sub = 0; sub < per_byte; ++sub) {
        const U32 pixel = ((offset + n) * 8) / bits + sub;
        const U32 x = pixel % w, y = pixel / w;
        U32 value;
        if (palette) {
          const bool eight =
              clut_eight(s.psm) || s.scenario == ClutScenario::Window16;
          const U32 i = s.csm   ? (y == 1 && x >= 16 && x < 272 ? x - 16 : 0)
                        : eight ? (x & 7) | ((y & 1) << 3) | ((x & 8) << 1) |
                                      ((y & 14) << 4)
                                : (x & 7) | ((y & 1) << 3);
          value = clut_palette_pixel(s, i, green);
        } else if (grid) {
          const U32 ix = (x ^ (x >> 2) ^ (x >> 4) ^ (x >> 6)) & 3;
          const U32 iy = (y ^ (y >> 2) ^ (y >> 4) ^ (y >> 6)) & 3;
          value = clut_eight(psm) ? indices[ix + iy * 4] : ix + iy * 4;
        } else if (s.scenario == ClutScenario::Bilinear)
          value = (x & 1) | ((y & 1) << 1);
        else
          value = s.scenario == ClutScenario::Csa8     ? 16
                  : s.scenario == ClutScenario::Canary ? 13
                                                       : index_value;
        byte |= bits == 4 ? ((value & 15) << (sub * 4))
                          : (value >> (((offset + n) * 8) % bits)) & 255;
      }
      part[n / 8] |= U64(byte) << ((n & 7) * 8);
    }
    p.qword(part[0], part[1]);
  }
}
inline U64 clut_tex(const ClutSpec &s, U32 base, U32 csa, U32 cld) {
  const bool grid = s.scenario == ClutScenario::Grid;
  const U32 pitch = s.psm == 0x13 || s.psm == 0x14 || grid ? 2 : 1;
  return texture_base / 256 | (U64(pitch) << 14) | (U64(s.psm) << 20) |
         (U64(grid ? 7 : 3) << 26) | (U64(grid ? 8 : 3) << 30) |
         (s.scenario == ClutScenario::Tcc ? 0 : 1ULL << 34) |
         (s.scenario == ClutScenario::Modulate ? 0 : 1ULL << 35) |
         (U64(base / 256) << 37) | (U64(s.cpsm) << 51) | (U64(s.csm) << 55) |
         (U64(csa) << 56) | (U64(cld) << 61);
}
inline void clut_draw(Packet &p, const ClutSpec &s, U32 left = 0,
                      U32 right = 64) {
  const bool stq = s.scenario == ClutScenario::Stq;
  p.ad(0, 6 | 16 | (stq ? 0 : 256));
  p.ad(1, (s.scenario == ClutScenario::Modulate ? 0x40808040ULL
           : s.scenario == ClutScenario::Tcc    ? 0x40808080ULL
                                                : 0x80808080ULL) |
              (0x3f800000ULL << 32));
  if (stq)
    p.st(0x3f000000, 0x3f000000, 0x40000000);
  const bool grid = s.scenario == ClutScenario::Grid;
  p.ad(3, grid                                   ? 1536ULL << 16
          : s.scenario == ClutScenario::Bilinear ? 16 | (16ULL << 16)
                                                 : 0);
  p.xyz(left, 0, 20);
  if (grid)
    p.ad(3, 1024 | (2560ULL << 16));
  p.xyz(right, 64, 20);
}
inline void build_clut(Packet &p, U32 index) {
  const auto s = clut_specs[index];
  const auto k = s.scenario;
  p.image(0, 0, 64, 64, 0x80112233);
  p.image(0x30, depth_base, 64, 64, 10);
  if (k == ClutScenario::Canary)
    p.image(0, texture_base, 8, 8, 0xa5a1b2c3);
  clut_upload(p, s, texture_base, false);
  clut_upload(p, s, palette_a, true);
  clut_upload(p, s, palette_b, true, true);
  for (U32 context = 0; context < 2; ++context) {
    p.ad(0x4c + context, 1ULL << 16);
    p.ad(0x4e + context, depth_base / 8192);
    p.ad(0x40 + context, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + context, 0);
    p.ad(0x47 + context, 0x30000);
    p.ad(0x42 + context, 0);
    p.ad(0x4a + context, 0);
    p.ad(0x14 + context, k == ClutScenario::Bilinear ? 1 | (1 << 5) : 1);
    p.ad(8 + context, 5);
  }
  p.ad(0x1a, 1);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0x49, 0);
  p.ad(0x3b, k == ClutScenario::Alpha0 || k == ClutScenario::Alpha1
                 ? 64 | (192ULL << 32)
                 : 128 | (128ULL << 32) |
                       (k == ClutScenario::Aem || k == ClutScenario::AemZero
                            ? 1ULL << 15
                            : 0));
  p.ad(0x1c, s.csm ? 8 | (1 << 6) | (1 << 12) : 0);
  p.ad(0x3f, 0);
  // Initialize both comparison registers and the retained bank independently
  // of preceding suite cases, then load the selected source.
  p.ad(6, clut_tex(s, palette_b, 0, 2));
  p.ad(6, clut_tex(s, palette_b, 0, 3));
  p.ad(6, clut_tex(s, palette_a, s.csa, 1));
  if (k == ClutScenario::Cond0 || k == ClutScenario::Diff0)
    p.ad(6, clut_tex(s, palette_a, s.csa, 2));
  if (k == ClutScenario::Cond1 || k == ClutScenario::Diff1)
    p.ad(6, clut_tex(s, palette_a, s.csa, 3));
  if (k == ClutScenario::Keep || k == ClutScenario::Reload ||
      k == ClutScenario::Cond0 || k == ClutScenario::Cond1 ||
      k == ClutScenario::Always0 || k == ClutScenario::Always1 ||
      k == ClutScenario::Tex2 || k == ClutScenario::Flush ||
      k == ClutScenario::SharedCbp) {
    if (k == ClutScenario::SharedCbp)
      p.ad(6, clut_tex(s, palette_a, s.csa, 2));
    clut_upload(p, s, palette_a, true, true);
    const U32 cld = k == ClutScenario::Reload || k == ClutScenario::Tex2 ? 1
                    : k == ClutScenario::Cond0 || k == ClutScenario::Always0 ||
                            k == ClutScenario::SharedCbp
                        ? 4
                    : k == ClutScenario::Cond1 || k == ClutScenario::Always1
                        ? 5
                        : 0;
    p.ad(k == ClutScenario::Tex2        ? 0x16
         : k == ClutScenario::SharedCbp ? 7
                                        : 6,
         clut_tex(s, palette_a, s.csa, cld));
    if (k == ClutScenario::Flush)
      p.ad(0x3f, 0);
  }
  if (k == ClutScenario::Diff0 || k == ClutScenario::Diff1) {
    const U32 cld = k == ClutScenario::Diff0 ? 4 : 5;
    p.ad(6, clut_tex(s, palette_b, s.csa, cld));
    clut_upload(p, s, palette_b, true, false);
    p.ad(6, clut_tex(s, palette_b, s.csa, cld));
  }
  if (k == ClutScenario::Partial)
    p.ad(6, clut_tex(s, palette_a, 0, 0));
  if (k == ClutScenario::Window16) {
    auto tex = clut_tex(s, palette_a, s.csa, 1);
    tex = (tex & ~(63ULL << 20)) | (19ULL << 20);
    p.ad(6, tex);
    p.ad(6, clut_tex(s, palette_a, 0, 0));
  }
  if (k == ClutScenario::Shared)
    p.ad(7, clut_tex(s, palette_b, s.csa, 1));
  if (k == ClutScenario::AlphaKeep || k == ClutScenario::AlphaZ)
    p.ad(0x47, 0x30000 | 1 | (6u << 1) | (64u << 4) |
                   (k == ClutScenario::AlphaZ ? 2u << 12 : 0));
  if (k == ClutScenario::DirtyLoad || k == ClutScenario::DirtyKeep) {
    clut_draw(p, s);
    p.ad(0x4c, (palette_a / 8192) | (1ULL << 16));
    p.ad(0x47, 0);
    p.ad(0, 6);
    p.ad(1, 0x80ff0000);
    p.sprite(0);
    p.ad(0x4c, 1ULL << 16);
    p.ad(0x47, 0x30000);
    p.ad(6,
         clut_tex(s, palette_a, s.csa, k == ClutScenario::DirtyLoad ? 1 : 0));
    clut_draw(p, s, 32, 64);
  } else {
    if (k == ClutScenario::IndexUpdate) {
      clut_draw(p, s);
      clut_upload(p, s, texture_base, false, false, 7);
    }
    clut_draw(p, s);
  }
  if (k == ClutScenario::Canary) {
    // Reinterpret the same words as CT32 so both external emulators can
    // observe the untouched RGB and the other nibble through ordinary output.
    p.ad(6, texture_base / 256 | (1ULL << 14) | (3ULL << 26) | (3ULL << 30) |
                (1ULL << 34) | (1ULL << 35));
    clut_draw(p, s);
  }
  p.ad(0x4c, 1ULL << 16);
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0x4e, (depth_base / 8192) | (1ULL << 32));
  p.ad(0x47, 0x30000);
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline U32 clut_expected(U32 index, U32 x, U32 y) {
  const auto s = clut_specs[index];
  if (s.scenario == ClutScenario::DirtyLoad)
    return x < 32 ? 0x800000ff : 0x80ff0000;
  if (s.scenario != ClutScenario::Grid)
    return cases[clut_first + index].color;
  constexpr char xs[] =
      "0123103223013210103201233210230123013210012310323210230110320123";
  constexpr char ys[] =
      "3210230110320123230132100123103223013210012310323210230110320123";
  constexpr U32 rgba8[]{0x80ff5a00, 0x80fe5b01, 0x80f85d07, 0x80f75208,
                        0x80f0550f, 0x80ef4a10, 0x80e0451f, 0x80df7a20,
                        0x80c0653f, 0x80bf1a40, 0x8080257f, 0x807fda80,
                        0x8040e5bf, 0x800faaf0, 0x8001a4fe, 0x8000a5ff};
  constexpr U32 rgba4[]{0x80ff5a00, 0x80fe5b01, 0x80fd5802, 0x80fc5903,
                        0x80fb5e04, 0x80fa5f05, 0x80f95c06, 0x80f85d07,
                        0x80f75208, 0x80f65309, 0x80f5500a, 0x80f4510b,
                        0x80f3560c, 0x80f2570d, 0x80f1540e, 0x80f0550f};
  constexpr U32 half8[]{0x80000000, 0x80080008, 0x80380038, 0x80000840,
                        0x80380878, 0x80001080, 0x803818f8, 0x80002000,
                        0x803838f8, 0x80404000, 0x807878f8, 0x80808000,
                        0x80b8b8f8, 0x80c0f080, 0x80f0f8f0, 0x80f8f8f8};
  constexpr U32 half4[]{0x80000000, 0x80080008, 0x80100010, 0x80180018,
                        0x80200020, 0x80280028, 0x80300030, 0x80380038,
                        0x80000840, 0x80080848, 0x80100850, 0x80180858,
                        0x80200860, 0x80280868, 0x80300870, 0x80380878};
  const U32 at = U32(xs[x] - '0') | (U32(ys[y] - '0') << 2);
  return s.cpsm == 0 ? (clut_eight(s.psm) ? rgba8[at] : rgba4[at])
                     : (clut_eight(s.psm) ? half8[at] : half4[at]);
}
