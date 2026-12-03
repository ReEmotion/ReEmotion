#pragma once
// Independent literal coverage grids; no product rasterization helper is used.
enum class PrimitiveScenario : U32 {
  Points,
  Line0,
  Line1,
  Line2,
  Line3,
  Line4,
  Line5,
  Line6,
  Line7,
  Fraction,
  Zero,
  Strip,
  Flat,
  Gouraud,
  Z,
  Uv,
  Stq,
  Fog,
  Context,
  Packed,
  Reglist,
  Triangle,
  TriangleReverse,
  Shared,
  Sprite,
  AaLine,
  AaAbe,
  AaAlpha,
  AaPabe,
  AaTest,
  AaTriangle,
  AaTriangleReverse,
  AaPoint,
  AaSprite,
  Clip,
  AaZbOnly,
};
struct PrimitiveSpec {
  PrimitiveScenario scenario;
};
inline constexpr PrimitiveSpec primitive_specs[]{
#define GS_PRIMITIVE_CASE(name, scenario, color, z)                            \
  {PrimitiveScenario::scenario},
#include "primitive_cases.def"
#undef GS_PRIMITIVE_CASE
};
inline constexpr const char *line_pixels[]{
    ".........X........XX........X...................................",
    "..................XX........XX..................................",
    ".........X........X.......X........X............................",
    "..................X.......X........X.......X....................",
    "...................................XX....XX.....................",
    ".............................X.....XX.....X.....................",
    ".............X.......X......X.......X...........................",
    ".....................X......X.......X......X....................",
    "..................XX........XX..................................",
};
inline bool primitive_aa_line(PrimitiveScenario k) {
  return (k >= PrimitiveScenario::AaLine && k <= PrimitiveScenario::AaTest) ||
         k == PrimitiveScenario::AaZbOnly;
}
inline void build_primitive(Packet &p, U32 index) {
  const auto k = primitive_specs[index].scenario;
  p.image(0, 0, 64, 64, 0);
  p.image(0x30, depth_base, 64, 64, 10);
  const bool texture =
      k == PrimitiveScenario::Uv || k == PrimitiveScenario::Stq;
  if (texture)
    p.image(0, texture_base, 8, 8, 0, true);
  for (U32 c = 0; c < 2; ++c) {
    p.ad(0x4c + c, 1ULL << 16);
    p.ad(0x4e + c, depth_base / 8192);
    p.ad(0x40 + c, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + c, 0);
    p.ad(0x47 + c, 0x30000);
    p.ad(0x42 + c, 0x44);
    p.ad(0x4a + c, 0);
    p.ad(6 + c, texture_base / 256 | (1ULL << 14) | (3ULL << 26) |
                    (3ULL << 30) | (1ULL << 34) | (1ULL << 35));
    p.ad(0x14 + c, 1);
    p.ad(8 + c, 5);
  }
  p.ad(0x1a, 1);
  p.ad(0x49, k == PrimitiveScenario::AaPabe ? 1 : 0);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0x3d, 0);
  const auto vertex = [&](U32 x16, U32 y16, U32 z = 20, U32 reg = 5) {
    p.ad(reg, U64(x16) | (U64(y16) << 16) | (U64(z) << 32));
  };
  p.ad(1, 0x3f80000080000080ULL);
  if (k == PrimitiveScenario::Points || k == PrimitiveScenario::AaPoint) {
    p.ad(0, k == PrimitiveScenario::AaPoint ? 128 : 0);
    vertex(23, 23, 0xfedcba98);
    vertex(40, 39, 0xfedcba98);
    vertex(55, 56, 0xfedcba98);
    vertex(72, 72, 0xfedcba98);
  } else if (k >= PrimitiveScenario::Line0 && k <= PrimitiveScenario::Line7) {
    constexpr U32 endpoints[8][4]{{1, 1, 5, 3}, {5, 3, 1, 1}, {1, 1, 3, 5},
                                  {3, 5, 1, 1}, {1, 5, 5, 3}, {5, 3, 1, 5},
                                  {5, 1, 3, 5}, {3, 5, 5, 1}};
    const auto &e = endpoints[U32(k) - U32(PrimitiveScenario::Line0)];
    p.ad(0, 1);
    p.ad(1, 0x3f80000080402010ULL);
    vertex(e[0] * 16, e[1] * 16, 0xfedcba98);
    vertex(e[2] * 16, e[3] * 16, 0xfedcba98);
  } else if (k == PrimitiveScenario::Fraction) {
    p.ad(0, 1);
    p.ad(1, 0x3f80000080402010ULL);
    vertex(20, 20);
    vertex(84, 52);
  } else if (k == PrimitiveScenario::Zero) {
    p.ad(0, 1);
    vertex(32, 32);
    vertex(32, 32);
  } else if (k == PrimitiveScenario::Strip) {
    p.ad(0, 2);
    vertex(16, 16);
    vertex(80, 16);
    vertex(80, 80, 30, 0xd); // Advances the strip without drawing.
    p.ad(1, 0x3f80000080800000ULL);
    vertex(16, 80, 30);
  } else if (k == PrimitiveScenario::Packed) {
    p.ad(0, 0);
    p.qword(1ULL | (1ULL << 60), 5);
    p.qword(32 | (48ULL << 32), 0xfedcba98);
  } else if (k == PrimitiveScenario::Reglist) {
    p.ad(0, 1);
    p.qword(1ULL | (1ULL << 58) | (3ULL << 60), 0x551);
    p.qword(0x3f80000080000080ULL, 16 | (16ULL << 16) | (20ULL << 32));
    p.qword(80 | (16ULL << 16) | (20ULL << 32), ~0ULL);
  } else if (k == PrimitiveScenario::Triangle ||
             k == PrimitiveScenario::TriangleReverse ||
             k == PrimitiveScenario::AaTriangle ||
             k == PrimitiveScenario::AaTriangleReverse ||
             k == PrimitiveScenario::Shared) {
    const bool aa = k == PrimitiveScenario::AaTriangle ||
                    k == PrimitiveScenario::AaTriangleReverse;
    const bool reverse = k == PrimitiveScenario::TriangleReverse ||
                         k == PrimitiveScenario::AaTriangleReverse;
    p.ad(0, 3 | (aa ? 128 : 0) | (k == PrimitiveScenario::Shared ? 64 : 0));
    const U32 end = k == PrimitiveScenario::Shared ? 80 : 96;
    if (k == PrimitiveScenario::Shared)
      p.ad(1, 0x3f80000040000080ULL);
    vertex(16, 16);
    vertex(reverse ? 16 : end, reverse ? end : 16);
    vertex(reverse ? end : 16, reverse ? 16 : end);
    if (k == PrimitiveScenario::Shared) {
      vertex(end, 16);
      vertex(end, end);
      vertex(16, end);
    }
  } else if (k == PrimitiveScenario::Sprite ||
             k == PrimitiveScenario::AaSprite) {
    p.ad(0, 6 | (k == PrimitiveScenario::AaSprite ? 128 : 0));
    vertex(20, 20, 10);
    vertex(84, 84, 20);
  } else if (primitive_aa_line(k)) {
    p.ad(0,
         1 | 128 |
             (k == PrimitiveScenario::AaAbe || k == PrimitiveScenario::AaAlpha
                  ? 64
                  : 0));
    if (k == PrimitiveScenario::AaAlpha)
      p.ad(1, 0x3f80000040000080ULL);
    if (k == PrimitiveScenario::AaTest || k == PrimitiveScenario::AaZbOnly)
      p.ad(0x47, 0x30000 | 1 | (5 << 1) | (32 << 4) |
                     (k == PrimitiveScenario::AaZbOnly ? 2 << 12 : 0));
    vertex(16, 20, 0xfedcba98);
    vertex(80, 20, 0xfedcba98);
  } else if (k == PrimitiveScenario::Clip) {
    p.ad(0, 1);
    p.ad(0x18, 64 | (64ULL << 32));
    p.ad(0x40, 1 | (3ULL << 16) | (1ULL << 32) | (6ULL << 48));
    vertex(32, 112);
    vertex(144, 112);
  } else {
    const U32 context = k == PrimitiveScenario::Context ? 1 : 0;
    p.ad(0, 1 | (context << 9) | (texture ? 16 : 0) |
                (k == PrimitiveScenario::Stq ? 0 : 256) |
                (k == PrimitiveScenario::Gouraud ? 8 : 0) |
                (k == PrimitiveScenario::Fog ? 32 : 0));
    if (k == PrimitiveScenario::Flat || k == PrimitiveScenario::Gouraud)
      p.ad(1, 0x3f80000080000000ULL);
    p.ad(3, 0);
    p.ad(2, 0);
    p.ad(0xa, 0);
    vertex(texture ? 0 : 16, 16, k == PrimitiveScenario::Z ? 8 : 20);
    if (k == PrimitiveScenario::Flat || k == PrimitiveScenario::Gouraud)
      p.ad(1, 0x3f80000080808080ULL);
    p.ad(3, texture ? 128 : 0);
    p.ad(2, 0x3f800000); // S=1, T=0.
    if (k == PrimitiveScenario::Stq)
      p.ad(1, 0x4000000080808080ULL); // Q=2.
    p.ad(0xa, 128ULL << 56);
    vertex(texture ? 128 : 80, 16, k == PrimitiveScenario::Z ? 16 : 20);
  }
  // Observable export strip, outside the independent 64x64 oracle.
  p.ad(0x49, 0);
  p.ad(0x18, 0);
  p.ad(0x47, 0);
  p.ad(0x4e, depth_base / 8192 | (1ULL << 32));
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline U32 primitive_color(U32 index, U32 x, U32 y) {
  if (x >= 8 || y >= 8)
    return 0;
  const auto k = primitive_specs[index].scenario;
  if (k == PrimitiveScenario::Points || k == PrimitiveScenario::AaPoint)
    return ((x == 1 && y == 1) || (x == 3 && y == 2) || (x == 3 && y == 4) ||
            (x == 5 && y == 5))
               ? 0x80000080
               : 0;
  if (k >= PrimitiveScenario::Line0 && k <= PrimitiveScenario::Line7)
    return line_pixels[U32(k) - U32(PrimitiveScenario::Line0)][y * 8 + x] == 'X'
               ? 0x80402010
               : 0;
  if (k == PrimitiveScenario::Fraction)
    return line_pixels[8][y * 8 + x] == 'X' ? 0x80402010 : 0;
  if (k == PrimitiveScenario::Zero)
    return 0;
  if (k == PrimitiveScenario::Strip)
    return y == 1 && x >= 1 && x <= 4   ? 0x80000080
           : y == 5 && x >= 2 && x <= 5 ? 0x80800000
                                        : 0;
  if (k == PrimitiveScenario::Packed)
    return x == 2 && y == 3 ? 0x80000080 : 0;
  if (k == PrimitiveScenario::Triangle ||
      k == PrimitiveScenario::TriangleReverse)
    return x >= 1 && y >= 1 && x + y < 7 ? 0x80000080 : 0;
  if (k == PrimitiveScenario::AaTriangle ||
      k == PrimitiveScenario::AaTriangleReverse)
    return x >= 1 && y >= 1 && x + y <= 7
               ? (x + y == 7 ? 0x7f00007f : 0x80000080)
               : 0;
  if (k == PrimitiveScenario::Shared)
    return x >= 1 && x < 5 && y >= 1 && y < 5 ? 0x40000040 : 0;
  if (k == PrimitiveScenario::Sprite || k == PrimitiveScenario::AaSprite)
    return x >= 2 && x <= 5 && y >= 2 && y <= 5 ? 0x80000080 : 0;
  if (primitive_aa_line(k)) {
    if (x < 1 || x > 4)
      return 0;
    if (k == PrimitiveScenario::AaTest || k == PrimitiveScenario::AaZbOnly)
      return y == 1 ? 0x60000060 : 0;
    if (k == PrimitiveScenario::AaAlpha)
      return y == 1 || y == 2 ? 0x40000040 : 0;
    if (k == PrimitiveScenario::AaPabe)
      return y == 1 ? 0x60000080 : y == 2 ? 0x1f000080 : 0;
    return y == 1 ? 0x60000060 : y == 2 ? 0x1f00001f : 0;
  }
  if (k == PrimitiveScenario::Clip)
    return x >= 1 && x <= 3 && y == 3 ? 0x80000080 : 0;
  if (k == PrimitiveScenario::Uv || k == PrimitiveScenario::Stq) {
    constexpr U32 stq[]{0, 0, 1, 2, 2, 3, 3, 3};
    return y == 1 ? colors[k == PrimitiveScenario::Stq ? stq[x] : x] : 0;
  }
  if (x >= 1 && x <= 4 && y == 1) {
    constexpr U32 gouraud[]{0x80000000, 0x80202020, 0x80404040, 0x80606060};
    // F=0..128 over four pixels; source 128 multiplied by F/256.
    constexpr U32 fog[]{0x80000000, 0x80000010, 0x80000020, 0x80000030};
    return k == PrimitiveScenario::Gouraud ? gouraud[x - 1]
           : k == PrimitiveScenario::Fog   ? fog[x - 1]
           : k == PrimitiveScenario::Flat  ? 0x80808080
                                           : 0x80000080;
  }
  return 0;
}
inline U32 primitive_z(U32 index, U32 x, U32 y) {
  const auto k = primitive_specs[index].scenario;
  const auto color = primitive_color(index, x, y);
  if (primitive_aa_line(k))
    return 10;
  if ((k == PrimitiveScenario::AaTriangle ||
       k == PrimitiveScenario::AaTriangleReverse) &&
      x + y == 7)
    return 10;
  if (k == PrimitiveScenario::Z && color) {
    constexpr U32 values[]{8, 10, 12, 14};
    return values[x - 1];
  }
  if (!color)
    return 10;
  if (k == PrimitiveScenario::Points || k == PrimitiveScenario::AaPoint ||
      k == PrimitiveScenario::Packed ||
      (k >= PrimitiveScenario::Line0 && k <= PrimitiveScenario::Line7))
    return 0xfedcba98;
  if (k == PrimitiveScenario::Strip && y == 5)
    return 30;
  return 20;
}
