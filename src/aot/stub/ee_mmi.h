#ifndef REEMOTION_EE_MMI_H
#define REEMOTION_EE_MMI_H
#include "ee_integer.h"

/* Architectural IDs, not source words: the decoder owns all encoding checks. */
enum {
#define EE_MMI(name, id, encoding, mask, select, schema, effects, cost)        \
  MMI_##name = id,
#include "reemotion/ps2/ee_mmi.def"
#undef EE_MMI
};
/* Keep B128 values inside function bodies: C ABIs lower by-value i128
 * differently on x86_64 and AArch64. These expression macros have no side
 * effects at call sites and create no target-dependent helper signature. */
#define mmi_get(c, r) ((r) ? (c)->gpr[(r)] : (ReEmotionB128)0)
#define mmi_lane(v, i, bits)                                                   \
  ((uint64_t)((v) >> ((i) * (bits))) & (UINT64_MAX >> (64 - (bits))))
#define mmi_words(lo, hi) ((ReEmotionB128)(lo) | ((ReEmotionB128)(hi) << 64))
static inline int64_t mmi_signed(uint64_t v, uint32_t bits) {
  const uint64_t sign = UINT64_C(1) << (bits - 1);
  return (int64_t)(v & (sign - 1)) - (int64_t)(v & sign);
}
static inline uint64_t mmi_clamp(int64_t v, uint32_t bits) {
  const int64_t bound = INT64_C(1) << (bits - 1);
  return (uint64_t)(v < -bound ? -bound : v >= bound ? bound - 1 : v);
}
/* Logical shifts plus explicit fill avoid implementation-defined signed shifts.
 */
static inline uint32_t mmi_asr(uint32_t v, uint32_t shift, uint32_t bits) {
  const uint32_t mask = UINT32_MAX >> (32 - bits);
  return shift && (v & (UINT32_C(1) << (bits - 1)))
             ? (v >> shift) | ((mask << (bits - shift)) & mask)
             : v >> shift;
}
static inline uint64_t mmi_div(uint32_t a, uint32_t b, uint32_t unsign) {
  uint32_t q, r;
  if (!b) {
    q = !unsign && (a & 0x80000000U) ? 1 : UINT32_MAX;
    r = a;
  } else if (!unsign && a == 0x80000000U && b == UINT32_MAX) {
    q = a;
    r = 0;
  } else if (unsign) {
    q = a / b;
    r = a % b;
  } else {
    const int64_t x = mmi_signed(a, 32), y = mmi_signed(b, 32);
    q = (uint32_t)(x / y);
    r = (uint32_t)(x % y);
  }
  return (uint64_t)q | ((uint64_t)r << 32);
}

/* All sources and accumulator halves are captured before writes. This routine
 * never advances PC, charges quota, calls Runtime, or accesses guest memory.
 * The caller passes canonical operands in assembler order; implicit banks are
 * described by the registry. All error exits precede architectural effects. */
static inline uint32_t reemotion_mmi_effect(struct ReEmotionEeContextV1 *c,
                                            uint32_t op, uint32_t d, uint32_t s,
                                            uint32_t t, uint64_t imm) {
  uint32_t effects = 0;
  switch (op) {
#define EE_MMI(name, id, encoding, mask, select, schema, flags, cost)          \
  case id:                                                                     \
    effects = flags;                                                           \
    break;
#include "reemotion/ps2/ee_mmi.def"
#undef EE_MMI
  default:
    return REEMOTION_RUNTIME_UNSUPPORTED;
  }
  if ((effects & 6) && !(c->state_features & 2))
    return REEMOTION_RUNTIME_UNSUPPORTED;
  const ReEmotionB128 a = mmi_get(c, s), b = mmi_get(c, t),
                      source = mmi_get(c, d);
  ReEmotionB128 result = 0, lo = mmi_words(c->lo0, c->lo1),
                hi = mmi_words(c->hi0, c->hi1);
  uint32_t bits = 0, kind = 0;
  switch (op) {
  case MMI_MADD:
  case MMI_MADDU:
  case MMI_MADD1:
  case MMI_MADDU1:
  case MMI_MULT1:
  case MMI_MULTU1: {
    const uint32_t bank = op == MMI_MADD1 || op == MMI_MADDU1 ||
                          op == MMI_MULT1 || op == MMI_MULTU1;
    const uint32_t unsign =
        op == MMI_MADDU || op == MMI_MADDU1 || op == MMI_MULTU1;
    uint64_t product = unsign
                           ? (uint64_t)(uint32_t)a * (uint32_t)b
                           : reemotion_signed_product((uint32_t)a, (uint32_t)b);
    if (op != MMI_MULT1 && op != MMI_MULTU1)
      product +=
          mmi_lane(lo, bank * 2, 32) | (mmi_lane(hi, bank * 2, 32) << 32);
    if (bank) {
      c->lo1 = reemotion_word_signed((uint32_t)product);
      c->hi1 = reemotion_word_signed((uint32_t)(product >> 32));
    } else {
      c->lo0 = reemotion_word_signed((uint32_t)product);
      c->hi0 = reemotion_word_signed((uint32_t)(product >> 32));
    }
    reemotion_scalar_put(c, d, reemotion_word_signed((uint32_t)product));
    return REEMOTION_RUNTIME_COMPLETED;
  }
  case MMI_DIV1:
  case MMI_DIVU1: {
    const uint64_t pair =
        mmi_div((uint32_t)source, (uint32_t)a, op == MMI_DIVU1);
    c->lo1 = reemotion_word_signed((uint32_t)pair);
    c->hi1 = reemotion_word_signed((uint32_t)(pair >> 32));
    return REEMOTION_RUNTIME_COMPLETED;
  }
  case MMI_MFHI1:
    reemotion_scalar_put(c, d, c->hi1);
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_MFLO1:
    reemotion_scalar_put(c, d, c->lo1);
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_MTHI1:
    c->hi1 = (uint64_t)source;
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_MTLO1:
    c->lo1 = (uint64_t)source;
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_PLZCW:
    reemotion_scalar_put(
        c, d,
        reemotion_leading_sign((uint32_t)a) |
            ((uint64_t)reemotion_leading_sign((uint32_t)(a >> 32)) << 32));
    return REEMOTION_RUNTIME_COMPLETED;
  /* SA's architectural encoding is opaque. This functional profile stores byte
   * counts, like PCSX2 and Play!'s MFSA view. Only saved values are valid MTSA
   * inputs; the mask also makes all host funnel shifts well-defined. */
  case MMI_MFSA:
    reemotion_scalar_put(c, d, c->sa);
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_MTSA:
    c->sa = (uint32_t)source & 15;
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_MTSAB:
    c->sa = ((uint32_t)source ^ (uint32_t)imm) & 15;
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_MTSAH:
    c->sa = (((uint32_t)source ^ (uint32_t)imm) & 7) * 2;
    return REEMOTION_RUNTIME_COMPLETED;
  case MMI_QFSRV: {
    const uint32_t shift = (c->sa & 15) * 8;
    result = shift ? (b >> shift) | (a << (128 - shift)) : b;
    break;
  }
  case MMI_POR:
    result = a | b;
    break;
  case MMI_PAND:
    result = a & b;
    break;
  case MMI_PXOR:
    result = a ^ b;
    break;
  case MMI_PNOR:
    result = ~(a | b);
    break;
  case MMI_PMFHI:
    result = hi;
    break;
  case MMI_PMFLO:
    result = lo;
    break;
  case MMI_PMTHI:
    hi = source;
    break;
  case MMI_PMTLO:
    lo = source;
    break;
  case MMI_PMTHL_LW:
    lo = (lo &
          ((ReEmotionB128)UINT32_MAX << 32 | (ReEmotionB128)UINT32_MAX << 96)) |
         mmi_lane(source, 0, 32) |
         ((ReEmotionB128)mmi_lane(source, 2, 32) << 64);
    hi = (hi &
          ((ReEmotionB128)UINT32_MAX << 32 | (ReEmotionB128)UINT32_MAX << 96)) |
         mmi_lane(source, 1, 32) |
         ((ReEmotionB128)mmi_lane(source, 3, 32) << 64);
    break;
  case MMI_PMFHL_LW:
  case MMI_PMFHL_UW:
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t lane = i * 2 + (op == MMI_PMFHL_UW);
      result |= (ReEmotionB128)mmi_lane(lo, lane, 32) << (i * 64);
      result |= (ReEmotionB128)mmi_lane(hi, lane, 32) << (i * 64 + 32);
    }
    break;
  case MMI_PMFHL_SLW:
    for (uint32_t i = 0; i < 2; ++i) {
      const uint64_t value =
          mmi_lane(lo, i * 2, 32) | (mmi_lane(hi, i * 2, 32) << 32);
      uint64_t clamped;
      if (!(value >> 63))
        clamped = value > INT32_MAX ? INT32_MAX : value;
      else
        clamped = value < UINT64_C(0xffffffff80000000)
                      ? UINT64_C(0xffffffff80000000)
                      : reemotion_word_signed((uint32_t)value);
      result |= (ReEmotionB128)clamped << (i * 64);
    }
    break;
  case MMI_PMFHL_LH:
  case MMI_PMFHL_SH:
    for (uint32_t i = 0; i < 8; ++i) {
      const ReEmotionB128 bank = (i & 2) ? hi : lo;
      const uint32_t lane = (i & 1) + (i / 4) * 2;
      const uint64_t value = mmi_lane(bank, lane, 32);
      const uint64_t half =
          op == MMI_PMFHL_SH ? mmi_clamp(mmi_signed(value, 32), 16) : value;
      result |= (ReEmotionB128)(half & 65535) << (i * 16);
    }
    break;
  case MMI_PCPYLD:
    result = mmi_words((uint64_t)b, (uint64_t)a);
    break;
  case MMI_PCPYUD:
    result = mmi_words((uint64_t)(a >> 64), (uint64_t)(b >> 64));
    break;
  case MMI_PEXT5:
  case MMI_PPAC5:
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t x = (uint32_t)mmi_lane(a, i, 32);
      const uint32_t v = op == MMI_PEXT5
                             ? ((x & 31) << 3) | ((x & 0x3e0) << 6) |
                                   ((x & 0x7c00) << 9) | ((x & 0x8000) << 16)
                             : ((x >> 3) & 31) | ((x >> 6) & 0x3e0) |
                                   ((x >> 9) & 0x7c00) | ((x >> 16) & 0x8000);
      result |= (ReEmotionB128)v << (i * 32);
    }
    break;
  case MMI_PEXEH:
  case MMI_PREVH:
  case MMI_PEXCH:
  case MMI_PCPYH:
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t j = i % 4, base = i - j;
      const uint32_t index = op == MMI_PREVH   ? 3 - j
                             : op == MMI_PCPYH ? 0
                             : op == MMI_PEXEH ? (j == 0   ? 2
                                                  : j == 2 ? 0
                                                           : j)
                                               : (j == 1   ? 2
                                                  : j == 2 ? 1
                                                           : j);
      result |= (ReEmotionB128)mmi_lane(a, base + index, 16) << (i * 16);
    }
    break;
  case MMI_PEXEW:
  case MMI_PEXCW:
  case MMI_PROT3W:
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t j = op == MMI_PROT3W  ? (i < 3 ? (i + 1) % 3 : 3)
                         : op == MMI_PEXEW ? (i == 0   ? 2
                                              : i == 2 ? 0
                                                       : i)
                                           : (i == 1   ? 2
                                              : i == 2 ? 1
                                                       : i);
      result |= (ReEmotionB128)mmi_lane(a, j, 32) << (i * 32);
    }
    break;
  case MMI_PINTH:
  case MMI_PINTEH:
    for (uint32_t i = 0; i < 4; ++i) {
      result |= (ReEmotionB128)mmi_lane(b, op == MMI_PINTH ? i : i * 2, 16)
                << (i * 32);
      result |= (ReEmotionB128)mmi_lane(a, op == MMI_PINTH ? i + 4 : i * 2, 16)
                << (i * 32 + 16);
    }
    break;
  case MMI_PSLLVW:
  case MMI_PSRLVW:
  case MMI_PSRAVW:
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t shift = (uint32_t)mmi_lane(b, i * 2, 32) & 31;
      const uint32_t x = (uint32_t)mmi_lane(a, i * 2, 32);
      const uint32_t value = op == MMI_PSLLVW   ? x << shift
                             : op == MMI_PSRLVW ? x >> shift
                                                : mmi_asr(x, shift, 32);
      result |= (ReEmotionB128)reemotion_word_signed(value) << (i * 64);
    }
    break;
  case MMI_PSLLH:
  case MMI_PSRLH:
  case MMI_PSRAH:
  case MMI_PSLLW:
  case MMI_PSRLW:
  case MMI_PSRAW: {
    bits = (op == MMI_PSLLH || op == MMI_PSRLH || op == MMI_PSRAH) ? 16 : 32;
    const uint32_t shift = (uint32_t)imm & (bits - 1);
    for (uint32_t i = 0; i < 128 / bits; ++i) {
      const uint32_t x = (uint32_t)mmi_lane(a, i, bits);
      const uint32_t v = op == MMI_PSLLH || op == MMI_PSLLW ? x << shift
                         : op == MMI_PSRLH || op == MMI_PSRLW
                             ? x >> shift
                             : mmi_asr(x, shift, bits);
      result |= (ReEmotionB128)(v & (UINT32_MAX >> (32 - bits))) << (i * bits);
    }
    break;
  }
  case MMI_PMULTW:
  case MMI_PMULTUW:
  case MMI_PMADDW:
  case MMI_PMADDUW:
  case MMI_PMSUBW:
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t x = (uint32_t)mmi_lane(a, i * 2, 32),
                     y = (uint32_t)mmi_lane(b, i * 2, 32);
      uint64_t v = op == MMI_PMULTUW || op == MMI_PMADDUW
                       ? (uint64_t)x * y
                       : reemotion_signed_product(x, y);
      const uint64_t accum =
          mmi_lane(lo, i * 2, 32) | (mmi_lane(hi, i * 2, 32) << 32);
      if (op == MMI_PMADDW || op == MMI_PMADDUW)
        v += accum;
      else if (op == MMI_PMSUBW)
        v = accum - v;
      const ReEmotionB128 mask = (ReEmotionB128)UINT64_MAX << (i * 64);
      lo = (lo & ~mask) |
           ((ReEmotionB128)reemotion_word_signed((uint32_t)v) << (i * 64));
      hi = (hi & ~mask) |
           ((ReEmotionB128)reemotion_word_signed((uint32_t)(v >> 32))
            << (i * 64));
      result |= (ReEmotionB128)v << (i * 64);
    }
    break;
  case MMI_PDIVW:
  case MMI_PDIVUW:
  case MMI_PDIVBW: {
    const ReEmotionB128 x = source, y = a;
    const uint32_t broadcast = op == MMI_PDIVBW;
    for (uint32_t i = 0; i < (broadcast ? 4U : 2U); ++i) {
      const uint32_t dividend =
          (uint32_t)mmi_lane(x, broadcast ? i : i * 2, 32);
      const uint32_t divisor =
          broadcast ? (uint32_t)mmi_signed(mmi_lane(y, 0, 16), 16)
                    : (uint32_t)mmi_lane(y, i * 2, 32);
      const uint64_t pair = mmi_div(dividend, divisor, op == MMI_PDIVUW);
      const uint32_t width = broadcast ? 32 : 64;
      const ReEmotionB128 mask =
          (ReEmotionB128)(broadcast ? UINT32_MAX : UINT64_MAX) << (i * width);
      lo = (lo & ~mask) |
           ((ReEmotionB128)(broadcast ? (uint32_t)pair
                                      : reemotion_word_signed((uint32_t)pair))
            << (i * width));
      hi = (hi & ~mask) |
           ((ReEmotionB128)(broadcast
                                ? (uint32_t)(pair >> 32)
                                : reemotion_word_signed((uint32_t)(pair >> 32)))
            << (i * width));
    }
    break;
  }
  case MMI_PMULTH:
  case MMI_PMADDH:
  case MMI_PMSUBH:
  case MMI_PHMADH:
  case MMI_PHMSBH: {
    uint32_t products[8];
    for (uint32_t i = 0; i < 8; ++i)
      products[i] = (uint32_t)(mmi_signed(mmi_lane(a, i, 16), 16) *
                               mmi_signed(mmi_lane(b, i, 16), 16));
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t word = (i / 4) * 2 + (i % 2), bank = (i / 2) % 2;
      uint32_t v = products[i];
      const ReEmotionB128 old = bank ? hi : lo;
      if (op == MMI_PMADDH)
        v += (uint32_t)mmi_lane(old, word, 32);
      else if (op == MMI_PMSUBH)
        v = (uint32_t)mmi_lane(old, word, 32) - v;
      else if (op == MMI_PHMADH || op == MMI_PHMSBH) {
        if (!(i & 1))
          v = op == MMI_PHMADH ? products[i] + products[i + 1]
                               : products[i + 1] - products[i];
        /* Odd accumulator words are architecturally undefined for horizontal
         * operations. Keep the observed PCSX2 product/complement convention. */
        else if (op == MMI_PHMSBH)
          v = ~v;
      }
      const ReEmotionB128 mask = (ReEmotionB128)UINT32_MAX << (word * 32);
      if (bank)
        hi = (hi & ~mask) | ((ReEmotionB128)v << (word * 32));
      else
        lo = (lo & ~mask) | ((ReEmotionB128)v << (word * 32));
    }
    for (uint32_t i = 0; i < 4; ++i)
      result |= (ReEmotionB128)mmi_lane((i & 1) ? hi : lo, (i / 2) * 2, 32)
                << (i * 32);
    break;
  }
  default:
    /* Lane-local families share the same unsigned extraction/packing. kind
     * selects arithmetic semantics, never an instruction-word escape hatch. */
    switch (op) {
      // clang-format off
#define LANES(B, S)                                                            \
  case MMI_PADD##S:                                                            \
    bits = B;                                                                  \
    kind = 1;                                                                  \
    break;                                                                     \
  case MMI_PSUB##S:                                                            \
    bits = B;                                                                  \
    kind = 2;                                                                  \
    break;                                                                     \
  case MMI_PCGT##S:                                                            \
    bits = B;                                                                  \
    kind = 3;                                                                  \
    break;                                                                     \
  case MMI_PCEQ##S:                                                            \
    bits = B;                                                                  \
    kind = 4;                                                                  \
    break;                                                                     \
  case MMI_PADDS##S:                                                           \
    bits = B;                                                                  \
    kind = 5;                                                                  \
    break;                                                                     \
  case MMI_PSUBS##S:                                                           \
    bits = B;                                                                  \
    kind = 6;                                                                  \
    break;                                                                     \
  case MMI_PADDU##S:                                                           \
    bits = B;                                                                  \
    kind = 7;                                                                  \
    break;                                                                     \
  case MMI_PSUBU##S:                                                           \
    bits = B;                                                                  \
    kind = 8;                                                                  \
    break;                                                                     \
  case MMI_PEXTL##S:                                                           \
    bits = B;                                                                  \
    kind = 9;                                                                  \
    break;                                                                     \
  case MMI_PEXTU##S:                                                           \
    bits = B;                                                                  \
    kind = 10;                                                                 \
    break;                                                                     \
  case MMI_PPAC##S:                                                            \
    bits = B;                                                                  \
    kind = 11;                                                                 \
    break;
    LANES(8, B)
    LANES(16, H)
    LANES(32, W)
#undef LANES
      // clang-format on
    case MMI_PMAXH:
      bits = 16;
      kind = 12;
      break;
    case MMI_PMAXW:
      bits = 32;
      kind = 12;
      break;
    case MMI_PMINH:
      bits = 16;
      kind = 13;
      break;
    case MMI_PMINW:
      bits = 32;
      kind = 13;
      break;
    case MMI_PABSH:
      bits = 16;
      kind = 14;
      break;
    case MMI_PABSW:
      bits = 32;
      kind = 14;
      break;
    case MMI_PADSBH:
      bits = 16;
      kind = 15;
      break;
    default:
      return REEMOTION_RUNTIME_UNSUPPORTED;
    }
    for (uint32_t i = 0; i < 128 / bits; ++i) {
      const uint64_t mask = UINT64_MAX >> (64 - bits), x = mmi_lane(a, i, bits),
                     y = mmi_lane(b, i, bits);
      const int64_t sx = mmi_signed(x, bits), sy = mmi_signed(y, bits);
      uint64_t v = 0;
      switch (kind) {
      case 1:
        v = x + y;
        break;
      case 2:
        v = x - y;
        break;
      case 3:
        v = sx > sy ? mask : 0;
        break;
      case 4:
        v = x == y ? mask : 0;
        break;
      case 5:
        v = mmi_clamp(sx + sy, bits);
        break;
      case 6:
        v = mmi_clamp(sx - sy, bits);
        break;
      case 7:
        v = x + y > mask ? mask : x + y;
        break;
      case 8:
        v = x < y ? 0 : x - y;
        break;
      case 9:
      case 10: {
        const uint32_t lane = i / 2 + (kind == 10 ? 64 / bits : 0);
        v = mmi_lane(i & 1 ? a : b, lane, bits);
        break;
      }
      case 11: {
        const uint32_t half = 64 / bits;
        v = mmi_lane(i < half ? b : a, (i % half) * 2, bits);
        break;
      }
      case 12:
        v = sx > sy ? x : y;
        break;
      case 13:
        v = sx < sy ? x : y;
        break;
      case 14:
        v = mmi_clamp(sx < 0 ? -sx : sx, bits);
        break;
      case 15:
        v = i < 4 ? x - y : x + y;
        break;
      }
      result |= (ReEmotionB128)(v & mask) << (i * bits);
    }
  }
  if (effects & 4) {
    c->lo0 = (uint64_t)lo;
    c->lo1 = (uint64_t)(lo >> 64);
    c->hi0 = (uint64_t)hi;
    c->hi1 = (uint64_t)(hi >> 64);
  }
  if ((effects & 1) && d)
    c->gpr[d] = result;
  return REEMOTION_RUNTIME_COMPLETED;
}
#undef mmi_get
#undef mmi_lane
#undef mmi_words
#endif
