#pragma once
enum class TransferScenario : U32 {
  Copy,
  Overlap0,
  Overlap1,
  Overlap2,
  Overlap3,
  Hwreg32,
  Hwreg24,
  Abort24,
  Read
};
struct TransferSpec {
  U32 source, target;
  TransferScenario scenario;
};
inline constexpr TransferSpec transfer_specs[]{
#define GS_TRANSFER_CASE(name, source, target, scenario, color, z)             \
  {source, target, TransferScenario::scenario},
#include "transfer_cases.def"
#undef GS_TRANSFER_CASE
};
inline U32 transfer_bpp(U32 p) {
  return p == 0x14 || p == 0x24 || p == 0x2c           ? 4
         : p == 0x13 || p == 0x1b                      ? 8
         : p == 1 || p == 0x31                         ? 24
         : p == 2 || p == 10 || p == 0x32 || p == 0x3a ? 16
                                                       : 32;
}
inline bool transfer_read(U32 index) {
  if (cases[index].kind == Kind::Scan)
    return true;
  return cases[index].kind == Kind::Transfer &&
         transfer_specs[index - first_kind(Kind::Transfer)].scenario ==
             TransferScenario::Read;
}
inline U32 transfer_expected_word(U32 index, U32 word) {
  if (cases[index].kind == Kind::Scan)
    return scan_fifo_word(index - first_kind(Kind::Scan), word);
  const auto p = transfer_specs[index - first_kind(Kind::Transfer)].source;
  switch (p) {
  case 1:
  case 0x31: {
    constexpr U32 words[]{0x20804020, 0x40208040, 0x80402080};
    return words[word % 3];
  }
  case 2:
  case 10:
  case 0x32:
  case 0x3a:
    return 0xc104c104;
  case 0x13:
  case 0x1b:
    return 0x02020202;
  case 0x14:
  case 0x24:
  case 0x2c:
    return 0x22222222;
  default:
    return 0xc0804020;
  }
}
inline void build_transfer(Packet &p, U32 index) {
  const auto s = transfer_specs[index];
  const auto k = s.scenario;
  const auto bits = transfer_bpp(s.source);
  const bool read = k == TransferScenario::Read;
  const bool overlap =
      k >= TransferScenario::Overlap0 && k <= TransferScenario::Overlap3;
  const bool indexed = s.target == 0x1b || s.target == 0x2c;
  const U32 width = read ? (bits == 32 ? 96 : bits == 16 ? 192 : 128) : 8;
  const U32 height = read      ? (bits == 8   ? 3
                                  : bits == 4 ? 6
                                              : 1)
                     : overlap ? 8
                               : 1;
  const U32 value = bits == 4 || bits == 8 ? 2
                    : bits == 16           ? 0xc104
                                           : 0xc0804020;
  const U32 target =
      overlap || k >= TransferScenario::Hwreg32 ? texture_base : 0x280000;
  p.image(0, 0, 64, 64, 0x80112233);
  p.image(0x30, depth_base, 64, 64, 10);
  if (k == TransferScenario::Hwreg32 || k == TransferScenario::Hwreg24 ||
      k == TransferScenario::Abort24) {
    if (k == TransferScenario::Abort24)
      p.image(0, texture_base, 8, 1, 0xc0804020);
    p.ad(0x50,
         U64(texture_base / 256) << 32 | (1ULL << 48) | (U64(s.source) << 56));
    p.ad(0x51, 0);
    p.ad(0x52, 8 | (1ULL << 32));
    p.ad(0x53, 0);
    if (k == TransferScenario::Hwreg32)
      for (U32 n = 0; n < 4; ++n)
        p.ad(0x54, 0xc0804020c0804020ULL);
    else if (k == TransferScenario::Hwreg24) {
      p.ad(0x54, 0x4020804020804020ULL);
      p.ad(0x3f, 0);
      p.qword(1ULL | (2ULL << 58), 0);
      p.qword(0x2080402080402080ULL, 0x8040208040208040ULL);
    } else {
      p.ad(0x54, 0x6655446655446655ULL);
      p.ad(0x53, 3);
    }
  } else if (overlap) {
    p.ad(0x50, U64(texture_base / 256) << 32 | (1ULL << 48));
    p.ad(0x51, 0);
    p.ad(0x52, 8 | (8ULL << 32));
    p.ad(0x53, 0);
    p.qword(16ULL | (2ULL << 58), 0);
    for (U32 at = 0; at < 64; at += 4) {
      U64 words[2]{};
      for (U32 n = 0; n < 4; ++n) {
        const U32 q = at + n;
        words[n / 2] |= U64(colors[(q % 8 + q / 8) & 7]) << ((n & 1) * 32);
      }
      p.qword(words[0], words[1]);
    }
  } else
    p.image(s.source, texture_base, width, height, value);
  if (!read && (k == TransferScenario::Copy || overlap)) {
    if (!overlap)
      p.image(0, target, 8, 8, 0xaabbccdd);
    const U32 direction =
        overlap ? U32(k) - U32(TransferScenario::Overlap0) : 0;
    p.ad(0x50, texture_base / 256 | (1ULL << 16) | U64(s.source) << 24 |
                   U64(target / 256) << 32 | (1ULL << 48) |
                   U64(s.target) << 56);
    p.ad(0x51,
         overlap ? (1ULL << 32) | (1ULL << 48) | (U64(direction) << 59) : 0);
    p.ad(0x52, overlap ? 7 | (7ULL << 32) : 8 | (1ULL << 32));
    p.ad(0x53, 2);
  }
  if (indexed && !read)
    p.image(0, 0x300000, 16, 16, 0x8000ff00);
  for (U32 c = 0; c < 2; ++c) {
    p.ad(0x4c + c, 1ULL << 16);
    p.ad(0x4e + c, depth_base / 8192);
    p.ad(0x40 + c, (63ULL << 16) | (63ULL << 48));
    p.ad(0x18 + c, 0);
    p.ad(0x47 + c, 0x30000);
    p.ad(0x42 + c, 0);
    p.ad(0x4a + c, 0);
    p.ad(6 + c,
         target / 256 | (1ULL << 14) | U64(s.target) << 20 | (3ULL << 26) |
             (3ULL << 30) | (1ULL << 34) | (1ULL << 35) |
             (indexed && !read ? (U64(0x300000 / 256) << 37) | (1ULL << 61)
                               : 0));
    p.ad(8 + c, 5);
    p.ad(0x14 + c, 1);
  }
  p.ad(0x3b, 0x40 | (0xc0ULL << 32));
  p.ad(0x1a, 1);
  p.ad(0x49, 0);
  p.ad(0x22, 0);
  p.ad(0x45, 0);
  p.ad(0x46, 1);
  p.ad(0, 6 | 256 | (read ? 0 : 16));
  p.ad(1, read ? 0x40446688 : 0x80808080);
  p.ad(3, 0);
  p.xyz(0, 0, 20);
  if (overlap)
    p.ad(3, 128 | (128ULL << 16));
  p.xyz(64, 64, 20);
  p.ad(0x40, (63ULL << 16) | (64ULL << 48));
  p.ad(0x47, 0);
  p.ad(0, 6);
  p.ad(1, 0);
  p.xyz(0, 64, 0);
  p.xyz(64, 65, 0);
  if (read) {
    p.ad(0x50, texture_base / 256 | (U64((width + 63) / 64) << 16) |
                   U64(s.source) << 24);
    p.ad(0x51, 0);
    p.ad(0x52, width | (U64(height) << 32));
    p.ad(0x53, 1);
  }
  p.ad(0x61, 0);
}
inline U32 transfer_expected(U32 index, U32 x, U32 y) {
  const auto k = transfer_specs[index].scenario;
  if (k >= TransferScenario::Overlap0 && k <= TransferScenario::Overlap3) {
    constexpr char normal[] =
        "0123456710123456212345673234567043456701545670126567012376701234";
    constexpr char propagated[] =
        "0123456710123456210123453210123443210123543210126543210176543210";
    return colors[(k == TransferScenario::Overlap2
                       ? propagated
                       : normal)[(y / 8) * 8 + x / 8] -
                  '0'];
  }
  return cases[first_kind(Kind::Transfer) + index].color;
}
