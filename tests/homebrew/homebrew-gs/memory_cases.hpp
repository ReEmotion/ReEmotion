#pragma once
enum class MemoryScenario : U32 {
  Frame,
  Grid,
  Texture,
  Aem,
  AemAlpha,
  Wrap,
  WrapUpdate,
  ClutWrap,
  Narrow,
  RowAlias
};
struct MemorySpec {
  U32 frame, texture;
  MemoryScenario scenario;
};
inline constexpr MemorySpec memory_specs[]{
#define GS_MEMORY_CASE(name, frame, texture, scenario, color, z)               \
  {frame, texture, MemoryScenario::scenario},
#include "memory_cases.def"
#undef GS_MEMORY_CASE
};
inline void memory_payload(Packet &p, U32 psm, U32 base, U32 pitch, U32 width,
                           U32 height, U32 first, U32 last, U32 split) {
  const U32 bits = psm == 0x13 ? 8 : psm == 0x14 ? 4 : 32;
  p.ad(0x50, U64(base / 256) << 32 | U64(pitch / 64) << 48 | U64(psm) << 56);
  p.ad(0x51, 0);
  p.ad(0x52, width | U64(height) << 32);
  p.ad(0x53, 0);
  const U32 bytes = (width * height * bits + 7) / 8;
  p.qword(U64((bytes + 15) / 16) | (2ULL << 58) | (1ULL << 15), 0);
  for (U32 offset = 0; offset < bytes; offset += 16) {
    U64 parts[2]{};
    for (U32 n = 0; n < 16 && offset + n < bytes; ++n) {
      const U32 at = offset + n, row = at * 8 / bits / width;
      const U32 value = row < split ? first : last;
      const U32 byte =
          bits == 4 ? (value & 15) * 17 : (value >> ((at * 8) % bits)) & 255;
      parts[n / 8] |= U64(byte) << ((n % 8) * 8);
    }
    p.qword(parts[0], parts[1]);
  }
}
inline void build_memory(Packet &p, U32 index) {
  const auto s = memory_specs[index];
  const auto k = s.scenario;
  const bool half = (s.frame & 15) == 2 || (s.frame & 15) == 10;
  const bool frame = k == MemoryScenario::Frame || k == MemoryScenario::Grid;
  const bool wrap =
      k == MemoryScenario::Wrap || k == MemoryScenario::WrapUpdate;
  const bool indexed =
      k == MemoryScenario::ClutWrap || k == MemoryScenario::Narrow;
  const U32 source_base = wrap ? 0x3fff00 : texture_base;
  // The CT24 high-byte canary is installed using its 32-bit storage
  // counterpart.
  p.image((s.frame & 15) == 1 ? s.frame - 1 : s.frame, 0, 64, 64,
          half                  ? 0x8886
          : (s.frame & 15) == 1 ? 0xab112233
                                : 0x80112233);
  p.image(0x30, depth_base, 64, 64, 10);
  if (!frame && !indexed && k != MemoryScenario::RowAlias) {
    const bool thalf =
        s.texture == 10 || s.texture == 0x32 || s.texture == 0x3a;
    const U32 value = k == MemoryScenario::Aem        ? 0
                      : k == MemoryScenario::AemAlpha ? 0x8000
                      : wrap                          ? 0x800000ff
                      : thalf                         ? 0xc104
                                                      : 0xc0804020;
    p.image(s.texture, source_base, wrap ? 16 : 8, wrap ? 16 : 8, value);
  }
  if (indexed) {
    p.image(0, k == MemoryScenario::ClutWrap ? 0x3fff00 : 0x300000, 16, 16,
            0x800000ff);
    if (k == MemoryScenario::ClutWrap)
      p.image(0x13, texture_base, 8, 8, 16);
    else {
      // CSM1 entry 1 is red; entry 2 is green. The second page wins.
      p.ad(0x50, (U64(0x300000 / 256) << 32) | (1ULL << 48));
      p.ad(0x51, 2ULL << 32);
      p.ad(0x52, 1 | (1ULL << 32));
      p.ad(0x53, 0);
      p.qword(1ULL | (2ULL << 58) | (1ULL << 15), 0);
      p.qword(0x8000ff00, 0);
      const U32 rows = s.texture == 0x13 ? 128 : 256;
      memory_payload(p, s.texture, texture_base, 64, 64, rows, 1, 2, rows / 2);
    }
  }
  if (k == MemoryScenario::RowAlias)
    memory_payload(p, 0, texture_base, 64, 128, 33, 0x800000ff, 0x8000ff00, 32);
  for (U32 c = 0; c < 2; ++c) {
    p.ad(0x4c + c, (1ULL << 16) | U64(s.frame) << 24);
    p.ad(0x4e + c, depth_base / 8192);
    p.ad(0x40 + c, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + c, 0);
    p.ad(0x47 + c, 0x30000);
    p.ad(0x42 + c, 0);
    p.ad(0x4a + c, 0);
    const U32 tbp =
        k == MemoryScenario::RowAlias ? texture_base + 8192 : source_base;
    const U64 clut =
        indexed
            ? (U64((k == MemoryScenario::ClutWrap ? 0x3fff00 : 0x300000) / 256)
               << 37) |
                  (1ULL << 61)
            : 0;
    p.ad(0x1c, 1); // Ignored by the selected CSM1 layout.
    p.ad(6 + c, tbp / 256 | (1ULL << 14) | U64(s.texture) << 20 |
                    U64(wrap ? 4 : 3) << 26 | U64(wrap ? 4 : 3) << 30 |
                    (1ULL << 34) | (1ULL << 35) | clut);
    p.ad(8 + c, 5);
    p.ad(0x14 + c, 1);
  }
  p.ad(0x3b, 0x40 | (0xc0ULL << 32) |
                 (k == MemoryScenario::Aem || k == MemoryScenario::AemAlpha
                      ? 1ULL << 15
                      : 0));
  p.ad(0x1a, 1);
  p.ad(0x49, 0);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0, 6 | 256 | (frame ? 0 : 16));
  p.ad(1, frame ? 0x40446688 : 0x80808080);
  const U32 uv = wrap ? 8 * 16 : 0;
  p.ad(3, uv);
  if (k == MemoryScenario::Grid) {
    p.ad(1, 0x800000ff);
    p.xyz(0, 0, 20);
    p.xyz(32, 32, 20);
    // Keep depth uniformly observable without changing the remaining color.
    p.ad(0x4c, (1ULL << 16) | U64(s.frame) << 24 | (0xffffffffULL << 32));
    p.sprite(20);
    p.ad(0x4c, (1ULL << 16) | U64(s.frame) << 24);
  } else
    p.sprite(20);
  if (k == MemoryScenario::WrapUpdate) {
    p.image(0, source_base, 16, 16, 0x8000ff00);
    p.sprite(20);
  }
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0x47, 0);
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline U32 memory_expected(U32 index, U32 x, U32 y) {
  if (memory_specs[index].scenario == MemoryScenario::Grid && x < 32 && y < 32)
    return 0x801f;
  return cases[first_kind(Kind::Memory) + index].color;
}
