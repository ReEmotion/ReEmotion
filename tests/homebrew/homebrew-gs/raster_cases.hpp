#pragma once
enum class RasterScenario : U32 { Repeat, Shared };
struct RasterSpec {
  U32 frame, depth;
  RasterScenario scenario;
  U32 arg, first, second;
};
inline constexpr RasterSpec raster_specs[]{
#define GS_RASTER_CASE(name, frame, depth, scenario, arg, first, second)       \
  {frame, depth, RasterScenario::scenario, arg, first, second},
#include "raster_cases.def"
#undef GS_RASTER_CASE
};
inline U32 raster_height(RasterSpec s) { return s.frame == 2 ? 64 : 32; }
inline U32 raster_color(U32 index, U32, U32 y) {
  const auto s = raster_specs[index];
  if (s.scenario == RasterScenario::Repeat) {
    const U32 page = y / (s.frame == 2 || s.frame == 10 ? 64 : 32);
    return page == 1 ? s.second : s.first;
  }
  const U32 height = raster_height(s);
  return y >= height      ? (s.frame == 1 ? 0xab00000a : 10)
         : y < height / 2 ? s.first
                          : s.second;
}
inline U32 raster_z(U32 index, U32 x, U32 y) {
  const auto s = raster_specs[index];
  if (s.scenario == RasterScenario::Repeat)
    return 10;
  // Independent raw aliases: Z32/Z24 and Z16S flip Y16; Z16 flips Y32.
  return raster_color(index, x ^ 32, y ^ (s.depth == 0x32 ? 32 : 16));
}
inline void build_raster(Packet &p, U32 index) {
  const auto s = raster_specs[index];
  const bool repeat = s.scenario == RasterScenario::Repeat;
  const U32 page_height = s.frame == 2 || s.frame == 10 ? 64 : 32;
  p.image(s.frame == 1 ? 0 : s.frame, 0, 64, repeat ? page_height * 3 : 64,
          repeat         ? (s.frame == 2 || s.frame == 10 ? 0x801f : 0x800000ff)
          : s.frame == 1 ? 0xab00000a
                         : 10);
  p.image(s.depth == 0x31 ? 0x30 : s.depth, depth_base, 64, 64,
          s.depth == 0x31 ? 0xab00000a : 10);
  U64 mask = s.arg == 8 ? 0xffffffffULL : s.arg == 9 ? 0xff000000ULL : 0;
  if (repeat)
    mask = 0;
  p.ad(0x4c, (1ULL << 16) | (U64(s.frame) << 24) | (mask << 32));
  p.ad(0x4e, (repeat ? depth_base / 8192 : 0) | (U64(s.depth & 15) << 24) |
                 (repeat || s.arg == 7 ? 1ULL << 32 : 0));
  U32 test = repeat ? 0 : s.arg == 1 ? 0x50000 : s.arg == 2 ? 0x70000 : 0x30000;
  if (!repeat && s.arg >= 3 && s.arg <= 6)
    test |= 1 | ((s.arg - 3) << 12);
  p.ad(0x47, test);
  p.ad(0x40,
       (U64(repeat ? 127 : 63) << 16) |
           (U64((repeat ? page_height * 2 : raster_height(s)) - 1) << 48));
  p.ad(0x18, 0);
  p.ad(0x42, 0x44);
  p.ad(0x4a, 0);
  p.ad(0x1a, 1);
  p.ad(0x49, 0);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0, 6 | (repeat && s.arg ? 64 : 0));
  p.ad(1, repeat ? 0x40ff0000 : 0x40446688);
  p.xyz(0, 0, 20);
  p.xyz(repeat ? 128 : 64, repeat ? page_height * 2 : raster_height(s), 20);
  if (!repeat) {
    // Read the actual shared Z storage into the existing observed depth bank.
    // The controlled GS input performs this copy in every implementation.
    p.ad(0x50, (1ULL << 16) | (U64(s.depth) << 24) |
                   (U64(depth_base / 256) << 32) | (1ULL << 48) |
                   (U64(s.depth) << 56));
    p.ad(0x51, 0);
    p.ad(0x52, 64 | (64ULL << 32));
    p.ad(0x53, 2);
  }
  // Materialize a target even for rejected draws, beyond every checked page.
  p.ad(0x4c, (1ULL << 16) | (U64(s.frame) << 24));
  p.ad(0x47, 0);
  p.ad(0x4e, depth_base / 8192 | (U64(s.depth & 15) << 24) | (1ULL << 32));
  p.ad(0x40, (63ULL << 16) | (192ULL << 32) | (192ULL << 48));
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 192, 0);
  p.xyz(64, 193, 0);
  p.ad(0x61, 0);
}
