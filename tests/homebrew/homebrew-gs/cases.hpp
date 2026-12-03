#pragma once
#include <cstdint>

namespace gs_cases {
using U32 = std::uint32_t;
using U64 = std::uint64_t;
struct alignas(16) Qword {
  U64 lo, hi;
};
enum class Kind : U32 {
  Never,
  Always,
  GequalEqual,
  GreaterEqual,
  Greater,
  GequalLess,
  Unsigned,
  Mask,
  Disabled,
  Keep,
  FbOnly,
  ZbOnly,
  RgbOnly,
  Rgb24,
  Rgb16,
  FrameMask,
  ZbFail,
  SpriteZ,
  Xyzf,
  StqAd,
  Packed,
  ResetQ,
  Reglist,
  TriangleQ,
  StripQ,
  FanQ,
  SpriteQ,
  Uv,
  Context,
  ContextStq,
  TriangleZ,
  StripZ,
  FanZ,
  UploadZ,
  ColorAlias,
  FormatAlias,
  Eviction,
  Clut,
  Pixel,
  Pipeline,
  Memory,
  Transfer,
  Primitive,
  Mip,
  Scan,
  Raster,
  Boundary,
  Red
};
struct Case {
  const char *name;
  Kind kind;
  U32 psm, color, z;
};
inline constexpr Case cases[]{
#define GS_CASE(name, kind, psm, color, z) {#name, Kind::kind, psm, color, z},
#include "cases.def"
#undef GS_CASE
};
inline constexpr U32 count = sizeof(cases) / sizeof(cases[0]);
inline constexpr U32 first_kind(Kind kind) {
  for (U32 i = 0; i < count; ++i)
    if (cases[i].kind == kind)
      return i;
  return count;
}
inline U32 color_psm(U32 index);
inline constexpr U32 capacity = 4096, depth_base = 0x100000,
                     texture_base = 0x200000;
inline constexpr U32 colors[]{0x800000ff, 0x8000ff00, 0x80ff0000, 0x8000ffff,
                              0x80ff00ff, 0x80ffff00, 0x80808080, 0x80ffffff};
struct Packet {
  Qword *data;
  U32 size = 0;
  bool valid = true;
  void qword(U64 lo, U64 hi) {
    if (size == capacity) {
      valid = false;
      return;
    }
    data[size++] = {lo, hi};
  }
  void ad(U32 reg, U64 value) {
    qword(1ULL | (1ULL << 15) | (1ULL << 60), 14);
    qword(value, reg);
  }
  void image(U32 psm, U32 base, U32 width, U32 height, U32 value,
             bool texture = false) {
    const U32 bits = psm == 0x14 || psm == 0x24 || psm == 0x2c             ? 4
                     : psm == 0x13 || psm == 0x1b                          ? 8
                     : psm == 0x31 || psm == 1                             ? 24
                     : psm == 2 || psm == 10 || psm == 0x32 || psm == 0x3a ? 16
                                                                           : 32;
    const U32 alignment = psm == 0x13 || psm == 0x14 ? 128 : 64;
    const U32 pitch = (width + alignment - 1) / alignment * alignment;
    ad(0x50, U64(base / 256) << 32 | U64(pitch / 64) << 48 | U64(psm) << 56);
    ad(0x51, 0);
    ad(0x52, width | U64(height) << 32);
    ad(0x53, 0);
    const U32 bytes = (width * height * bits + 7) / 8;
    qword(U64((bytes + 15) / 16) | (2ULL << 58) | (1ULL << 15), 0);
    for (U32 offset = 0; offset < bytes; offset += 16) {
      U64 parts[2]{};
      for (U32 n = 0; n < 16 && offset + n < bytes; ++n) {
        const U32 pixel = (offset + n) * 8 / bits;
        U32 color = value;
        if (texture) {
          const U32 x = pixel % width;
          color = width == 16 ? (x < 1    ? colors[0]
                                 : x < 6  ? colors[1]
                                 : x < 13 ? colors[2]
                                          : colors[3])
                              : colors[x & 7];
        }
        const U32 byte = bits == 4
                             ? ((color & 15) * 17)
                             : (color >> (((offset + n) * 8) % bits)) & 255;
        parts[n / 8] |= U64(byte) << ((n % 8) * 8);
      }
      qword(parts[0], parts[1]);
    }
  }
  void xyz(U32 x, U32 y, U32 z, U32 reg = 5) {
    ad(reg, U64(x * 16) | U64(y * 16) << 16 | U64(z) << 32);
  }
  void st(U32 s, U32 t, U32 q) {
    ad(2, s | U64(t) << 32);
    ad(1, 0x80808080 | U64(q) << 32);
  }
  void sprite(U32 z, U32 height = 64) {
    xyz(0, 0, z);
    xyz(64, height, z);
  }
};
// Fixture fragments depend on helpers declared by earlier fragments.
// clang-format off
#include "clut_cases.hpp"
#include "memory_cases.hpp"
#include "pipeline_cases.hpp"
#include "pixel_cases.hpp"
#include "scan_cases.hpp"
#include "transfer_cases.hpp"
#include "primitive_cases.hpp"
#include "mip_cases.hpp"
#include "raster_cases.hpp"
#include "boundary_cases.hpp"
// clang-format on
inline U32 color_psm(U32 index) {
  return cases[index].kind == Kind::Raster
             ? raster_specs[index - first_kind(Kind::Raster)].frame
         : cases[index].kind == Kind::Memory
             ? memory_specs[index - first_kind(Kind::Memory)].frame
         : cases[index].kind == Kind::Pipeline
             ? pipeline_specs[index - first_kind(Kind::Pipeline)].psm
         : cases[index].kind == Kind::Pixel
             ? pixel_specs[index - first_kind(Kind::Pixel)].psm
         : cases[index].kind == Kind::Rgb16 ? 2
         : cases[index].kind == Kind::Rgb24 ? 1
                                            : 0;
}
inline void build(Packet &p, U32 index) {
  const auto c = cases[index];
  if (c.kind == Kind::Boundary) {
    build_boundary(p, index - first_kind(Kind::Boundary));
    return;
  }
  if (c.kind == Kind::Raster) {
    build_raster(p, index - first_kind(Kind::Raster));
    return;
  }
  if (c.kind == Kind::Scan) {
    ScanScript script;
    build_scan(p, index - first_kind(Kind::Scan), script);
    return;
  }
  if (c.kind == Kind::Mip) {
    build_mip(p, index - first_kind(Kind::Mip));
    return;
  }
  if (c.kind == Kind::Primitive) {
    build_primitive(p, index - first_kind(Kind::Primitive));
    return;
  }
  if (c.kind == Kind::Transfer) {
    build_transfer(p, index - first_kind(Kind::Transfer));
    return;
  }
  if (c.kind == Kind::Memory) {
    build_memory(p, index - first_kind(Kind::Memory));
    return;
  }
  if (c.kind == Kind::Pipeline) {
    build_pipeline(p, index - first_kind(Kind::Pipeline));
    return;
  }
  if (c.kind == Kind::Pixel) {
    build_pixel(p, index - first_kind(Kind::Pixel));
    return;
  }
  if (c.kind == Kind::Clut) {
    build_clut(p, index - clut_first);
    return;
  }
  const bool high = c.kind == Kind::Unsigned;
  p.image(0, 0, 64, 64, 0x80112233);
  if (color_psm(index) == 2)
    p.image(2, 0, 64, 64, 0x8886);
  if (c.psm == 0x31)
    p.image(0x30, depth_base, 64, 64, 0xab00000a);
  p.image(c.psm, depth_base, 64, 64, high ? 0x80000000 : 10);
  const bool textured = c.kind == Kind::StqAd || c.kind == Kind::Packed ||
                        c.kind == Kind::ResetQ || c.kind == Kind::Reglist ||
                        c.kind == Kind::TriangleQ || c.kind == Kind::StripQ ||
                        c.kind == Kind::FanQ || c.kind == Kind::SpriteQ ||
                        c.kind == Kind::Uv || c.kind == Kind::ContextStq;
  const U32 tw = c.kind == Kind::TriangleQ || c.kind == Kind::StripQ ||
                         c.kind == Kind::FanQ || c.kind == Kind::ContextStq
                     ? 4
                     : 3;
  if (textured)
    p.image(0, texture_base, 1u << tw, 8, 0, true);
  p.ad(0x3f, 0);
  for (U32 context = 0; context < 2; ++context) {
    p.ad(0x4c + context,
         (1ULL << 16) | U64(color_psm(index)) << 24 |
             (c.kind == Kind::FrameMask ? 0x00ff00ffULL << 32 : 0));
    p.ad(0x4e + context, (depth_base / 8192) | U64(c.psm & 15) << 24 |
                             (c.kind == Kind::Mask ? 1ULL << 32 : 0));
    p.ad(0x40 + context, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + context, 0);
    const U32 context_tw = c.kind == Kind::ContextStq && context == 0 ? 3 : tw;
    p.ad(6 + context, texture_base / 256 | (1ULL << 14) |
                          U64(context_tw) << 26 | (3ULL << 30) | (1ULL << 34) |
                          (1ULL << 35));
    p.ad(8 + context, 5);    // CLAMP in both axes.
    p.ad(0x14 + context, 1); // Fixed level zero, nearest.
    p.ad(0x42 + context, 0);
    p.ad(0x4a + context, 0);
  }
  p.ad(0x1a, 1);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0x49, 0);
  U32 method = 1, z = high ? 0x80000001 : 20, alpha = 0;
  if (c.kind == Kind::Never)
    method = 0;
  if (c.kind == Kind::GequalEqual || c.kind == Kind::GequalLess)
    method = 2;
  if (c.kind == Kind::GreaterEqual || c.kind == Kind::Greater || high ||
      c.kind == Kind::ZbFail)
    method = 3;
  if (c.kind == Kind::GequalEqual || c.kind == Kind::GreaterEqual)
    z = 10;
  if (c.kind == Kind::Greater)
    z = 11;
  if (c.kind == Kind::GequalLess || c.kind == Kind::ZbFail)
    z = 9;
  if (c.kind == Kind::Keep)
    alpha = 1;
  if (c.kind == Kind::FbOnly)
    alpha = 1 | (1u << 12);
  if (c.kind == Kind::ZbOnly || c.kind == Kind::ZbFail)
    alpha = 1 | (2u << 12);
  if (c.kind == Kind::RgbOnly || c.kind == Kind::Rgb24 || c.kind == Kind::Rgb16)
    alpha = 1 | (3u << 12);
  const U32 test =
      (c.kind == Kind::Disabled ? 0 : (1u << 16) | method << 17) | alpha;
  p.ad(0x47, test);
  p.ad(0x48, test);
  const U32 context =
      c.kind == Kind::Context || c.kind == Kind::ContextStq ? 1 : 0;
  if (context) {
    // Context zero cannot draw this result. CTXT must select the independent
    // context-one frame, depth mask, TEST and texture-size registers.
    p.ad(0x4c, (1ULL << 16) | (0xffffffffULL << 32));
    p.ad(0x4e, (depth_base / 8192) | (1ULL << 32));
    p.ad(0x47, 0x10000);
  }
  p.ad(0, (textured ? 16 : 0) | (c.kind == Kind::Uv ? 256 : 0) | 6 |
              (context << 9));
  p.ad(1,
       (c.kind == Kind::Red ? 0x800000ff : 0x40446688) | (0x3f800000ULL << 32));
  if (c.kind == Kind::TriangleQ || c.kind == Kind::TriangleZ) {
    p.ad(0, (c.kind == Kind::TriangleQ ? 16 : 0) | 3);
    const U32 right = 64;
    const U32 xs[]{0, right, right, 0, right, 0}, ys[]{0, 0, 64, 0, 64, 64};
    for (U32 n = 0; n < 6; ++n) {
      // 16*S = 29*x/128 - 11/4, Q = 1-x/128. Palette boundaries
      // 1,6,13 therefore cross screen columns 16,32,48 exactly.
      if (c.kind == Kind::TriangleQ)
        p.st(xs[n] ? 0x3f3c0000 : 0xbe300000, 0,
             xs[n] ? 0x3f000000 : 0x3f800000);
      p.xyz(xs[n], ys[n], c.kind == Kind::TriangleZ ? (xs[n] ? 16 : 8) : z);
    }
  } else if (c.kind == Kind::StripZ || c.kind == Kind::FanZ ||
             c.kind == Kind::StripQ || c.kind == Kind::FanQ) {
    const bool strip = c.kind == Kind::StripZ || c.kind == Kind::StripQ;
    const bool perspective = c.kind == Kind::StripQ || c.kind == Kind::FanQ;
    p.ad(0, (strip ? 4 : 5) | (perspective ? 16 : 0));
    const U32 xs[]{0, 64, strip ? 0u : 64u, strip ? 64u : 0u};
    const U32 ys[]{0, 0, 64, 64};
    for (U32 n = 0; n < 4; ++n) {
      if (perspective)
        p.st(xs[n] ? 0x3f3c0000 : 0xbe300000, 0,
             xs[n] ? 0x3f000000 : 0x3f800000);
      p.xyz(xs[n], ys[n], z);
    }
  } else if (c.kind == Kind::Packed || c.kind == Kind::ResetQ) {
    if (c.kind == Kind::ResetQ) {
      p.qword(1ULL | (1ULL << 60), 2);
      p.qword(0x3e8000003e800000ULL, 0x40800000);
      p.qword(2ULL | (2ULL << 60) | (1ULL << 15), 0x51);
    } else
      p.qword(2ULL | (3ULL << 60) | (1ULL << 15), 0x512);
    for (U32 n = 0; n < 2; ++n) {
      if (c.kind == Kind::Packed)
        p.qword(0x3e8000003f000000ULL, 0x40000000);
      p.qword(0x0000008000000080ULL, 0x0000008000000080ULL);
      p.qword(n ? 1024ULL | (1024ULL << 32) : 0, z);
    }
  } else if (c.kind == Kind::Reglist) {
    p.qword(2ULL | (1ULL << 58) | (3ULL << 60) | (1ULL << 15), 0x512);
    p.qword(0x3e8000003f000000ULL, 0x4000000080808080ULL);
    p.qword(U64(z) << 32, 0x3e8000003f000000ULL);
    p.qword(0x4000000080808080ULL, 1024ULL | (1024ULL << 16) | U64(z) << 32);
  } else {
    if (textured && c.kind != Kind::Uv)
      p.st(c.kind == Kind::ContextStq ? 0x3f800000 : 0x3f000000, 0x3e800000,
           c.kind == Kind::SpriteQ ? 0x40800000 : 0x40000000);
    if (c.kind == Kind::Uv) {
      p.st(0, 0, 0x40000000);
      p.ad(3, 32 | (16ULL << 16));
    }
    p.xyz(0, 0, c.kind == Kind::SpriteZ ? 99 : z, c.kind == Kind::Xyzf ? 4 : 5);
    if (c.kind == Kind::SpriteQ)
      p.st(0x3f000000, 0x3e800000, 0x40000000);
    p.xyz(64, 64, c.kind == Kind::Xyzf ? z | 0xff000000 : z,
          c.kind == Kind::Xyzf ? 4 : 5);
  }
  // These transitions deliberately have no intermediate FINISH/readback. A
  // draw/upload must synchronize dirty aliases before the next use itself.
  if (c.kind == Kind::UploadZ) {
    p.image(0x30, depth_base, 64, 64, 30);
    p.ad(0x47, 0x70000);
    p.ad(1, 0x800000ff);
    p.sprite(31);
  } else if (c.kind == Kind::ColorAlias) {
    p.ad(0x4c, (depth_base / 8192) | (1ULL << 16));
    p.ad(0x47, 0); // Color aliases the earlier depth after Z is disabled.
    p.ad(1, 0x40abcdef);
    p.sprite(0);
    p.ad(0x4c, 1ULL << 16);
    p.ad(0x47, 0x70000);
    p.ad(1, 0x800000ff);
    p.sprite(0x40abc000); // Fails against the newly written alias bytes.
  } else if (c.kind == Kind::FormatAlias) {
    p.ad(0x40, (63ULL << 16) | (127ULL << 48));
    p.ad(0x4e, (depth_base / 8192) | (2ULL << 24));
    p.sprite(0x30, 128); // Two Z16 pages, both filled with raw halfword 0x0030.
    p.ad(0x40, (63ULL << 16) | (63ULL << 48));
    p.ad(0x4e, depth_base / 8192);
    p.ad(0x47, 0x70000);
    p.ad(1, 0x800000ff);
    p.sprite(0x00300031); // Z32 now reads 0x00300030 from those same bytes.
  } else if (c.kind == Kind::Eviction) {
    p.ad(0x4c, (1ULL << 16) | (0xffffffffULL << 32));
    for (U32 n = 0; n < 10; ++n) {
      p.ad(0x4e, (depth_base + n * 0x20000) / 8192);
      p.sprite(100 + n);
    }
    p.ad(0x4c, 1ULL << 16);
    p.ad(0x4e, depth_base / 8192);
    p.ad(0x47, 0x70000);
    p.ad(1, 0x800000ff);
    p.sprite(101); // Reuse the evicted first view; its committed Z is 100.
  }
  // A strip outside the 64x64 oracle forces a real observable draw even when
  // the tested primitive is rejected (for example ZTST=NEVER). All engines
  // receive this same strip; it never changes the compared color/depth area.
  p.ad(0x4c, (1ULL << 16) | U64(color_psm(index)) << 24);
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0x4e, (depth_base / 8192) | U64(c.psm & 15) << 24 | (1ULL << 32));
  p.ad(0x47, 0x30000);
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  p.ad(0x61, 0);
}
inline U32 expected_color(U32 index, U32 x, U32 y = 0) {
  if (cases[index].kind == Kind::Boundary)
    return boundary_color(index - first_kind(Kind::Boundary), x, y);
  if (cases[index].kind == Kind::Raster)
    return raster_color(index - first_kind(Kind::Raster), x, y);
  if (cases[index].kind == Kind::Scan)
    return scan_expected(index - first_kind(Kind::Scan), x, y);
  if (cases[index].kind == Kind::Mip)
    return mip_expected(index - first_kind(Kind::Mip), x, y,
                        cases[index].color);
  if (cases[index].kind == Kind::Primitive)
    return primitive_color(index - first_kind(Kind::Primitive), x, y);
  if (cases[index].kind == Kind::Transfer)
    return transfer_expected(index - first_kind(Kind::Transfer), x, y);
  if (cases[index].kind == Kind::Memory)
    return memory_expected(index - first_kind(Kind::Memory), x, y);
  if (cases[index].kind == Kind::Pipeline)
    return pipeline_expected(index - first_kind(Kind::Pipeline), x, y);
  if (cases[index].kind == Kind::Clut)
    return clut_expected(index - clut_first, x, y);
  if (cases[index].kind == Kind::TriangleQ ||
      cases[index].kind == Kind::StripQ || cases[index].kind == Kind::FanQ)
    return x < 16   ? colors[0]
           : x < 32 ? colors[1]
           : x < 48 ? colors[2]
                    : colors[3];
  return cases[index].color;
}
inline U32 expected_z(U32 index, U32 x, U32 y = 0) {
  if (cases[index].kind == Kind::Raster)
    return raster_z(index - first_kind(Kind::Raster), x, y);
  if (cases[index].kind == Kind::Mip)
    return mip_expected_z(index - first_kind(Kind::Mip), x, y);
  if (cases[index].kind == Kind::Primitive)
    return primitive_z(index - first_kind(Kind::Primitive), x, y);
  if (cases[index].kind == Kind::Pipeline) {
    const auto k = pipeline_specs[index - first_kind(Kind::Pipeline)].scenario;
    if (k == PipelineScenario::ScanDate || pipeline_masked(k, y))
      return 10;
  }
  if (cases[index].kind == Kind::TriangleZ)
    return 8 + x / 8;
  return cases[index].z;
}
} // namespace gs_cases
