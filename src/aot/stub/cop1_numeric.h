#ifndef REEMOTION_COP1_NUMERIC_H
#define REEMOTION_COP1_NUMERIC_H
/* Stub numeric core, also compiled by the interpreter adapter. */
#include "reemotion/runtime/abi_constants.h"
#include <stddef.h>
#include <stdint.h>
struct ReEmotionCop1ResultV1 {
  /* Adapters replace only cause_mask bits and OR sticky_set into FCSR.
   * This result describes one operation, not a complete control register. */
  uint32_t bits, cause_mask, cause_value, sticky_set;
};
#ifdef __cplusplus
static_assert(sizeof(ReEmotionCop1ResultV1) == REEMOTION_COP1_RESULT_BYTES);
static_assert(offsetof(ReEmotionCop1ResultV1, bits) == 0);
static_assert(offsetof(ReEmotionCop1ResultV1, cause_mask) == 4);
static_assert(offsetof(ReEmotionCop1ResultV1, cause_value) == 8);
static_assert(offsetof(ReEmotionCop1ResultV1, sticky_set) == 12);
#else
_Static_assert(sizeof(struct ReEmotionCop1ResultV1) ==
                   REEMOTION_COP1_RESULT_BYTES,
               "COP1 result size");
_Static_assert(offsetof(struct ReEmotionCop1ResultV1, bits) == 0,
               "COP1 bits offset");
_Static_assert(offsetof(struct ReEmotionCop1ResultV1, cause_mask) == 4,
               "COP1 mask offset");
_Static_assert(offsetof(struct ReEmotionCop1ResultV1, cause_value) == 8,
               "COP1 cause offset");
_Static_assert(offsetof(struct ReEmotionCop1ResultV1, sticky_set) == 12,
               "COP1 result layout");
#endif
#define COP1_INLINE static inline
#define COP1_SIGN 0x80000000U
#define COP1_MAX 0x7f7fffffU
#define COP1_C (1U << 23)
#define COP1_I (1U << 17)
#define COP1_D (1U << 16)
#define COP1_O (1U << 15)
#define COP1_U (1U << 14)
COP1_INLINE uint32_t cop1_normalize(uint32_t bits) {
  /* Arithmetic-only profile conversion: exponent zero becomes signed zero and
   * exponent 255 saturates to signed host max-finite. Raw transfers bypass
   * this. */
  const uint32_t exponent = bits & 0x7f800000U;
  if (!exponent)
    return bits & COP1_SIGN;
  return exponent == 0x7f800000U ? (bits & COP1_SIGN) | COP1_MAX : bits;
}
COP1_INLINE float cop1_float(uint32_t bits) {
  float value;
  __builtin_memcpy(&value, &bits, 4);
  return value;
}
COP1_INLINE uint32_t cop1_bits(float value) {
  uint32_t bits;
  __builtin_memcpy(&bits, &value, 4);
  return bits;
}
COP1_INLINE float cop1_input(uint32_t bits) {
  return cop1_float(cop1_normalize(bits));
}
COP1_INLINE int cop1_zero(uint32_t bits) { return !(bits & 0x7f800000U); }
COP1_INLINE void cop1_finish(struct ReEmotionCop1ResultV1 *out, float value,
                             double wide, uint32_t mask) {
  /* The float supplies the rounded value; the wider calculation diagnoses
   * range loss that rounding or flushing may already have hidden. Neither
   * path reproduces the EE extended finite range. */
  out->bits = cop1_bits(value);
  out->cause_mask = mask;
  out->cause_value = 0;
  out->sticky_set = 0;
  const double magnitude = __builtin_fabs(wide);
  const int overflow = magnitude > (double)0x1.fffffep127f;
  const int underflow = magnitude != 0 && magnitude < (double)0x1p-126f;
  if (overflow)
    out->bits = (out->bits & COP1_SIGN) | COP1_MAX;
  else if (underflow || !(out->bits & 0x7f800000U))
    out->bits &= COP1_SIGN;
  else if ((out->bits & 0x7f800000U) == 0x7f800000U)
    out->bits = (out->bits & COP1_SIGN) | COP1_MAX;
  if (overflow && (mask & COP1_O)) {
    /* An operation may clamp without exposing O/U causes. The caller's mask
     * specifies which flags this opcode can replace, not its value policy. */
    out->cause_value |= COP1_O;
    out->sticky_set |= 1U << 4;
  }
  if (underflow && (mask & COP1_U)) {
    out->cause_value |= COP1_U;
    out->sticky_set |= 1U << 3;
  }
}
/* Accurate-v1 ADD/SUB: one alignment guard bit, no sticky contribution.
 * This intentionally differs from IEEE addition; all shifts are bounded.
 * Extended EE exponent255 inputs still use the selected saturation policy. */
COP1_INLINE uint32_t cop1_guard_add(uint32_t a, uint32_t b) {
  a = cop1_normalize(a);
  b = cop1_normalize(b);
  if (!(a & ~COP1_SIGN) && !(b & ~COP1_SIGN))
    return a & b;
  if (!(a & ~COP1_SIGN))
    return b;
  if (!(b & ~COP1_SIGN))
    return a;
  if ((a & ~COP1_SIGN) < (b & ~COP1_SIGN)) {
    /* Order magnitudes so opposite-sign subtraction cannot wrap and the
     * larger operand supplies the surviving sign. */
    uint32_t t = a;
    a = b;
    b = t;
  }
  int exponent = (int)((a >> 23) & 255U);
  const unsigned distance = (unsigned)exponent - ((b >> 23) & 255U);
  uint32_t left = ((a & 0x7fffffU) | 0x800000U) << 1;
  uint32_t right = ((b & 0x7fffffU) | 0x800000U) << 1;
  right = distance >= 25 ? 0 : right >> distance;
  /* Alignment loses discarded bits instead of forming an IEEE sticky bit.
   * Exact cancellation below returns positive zero. */
  uint32_t magnitude = (a ^ b) & COP1_SIGN ? left - right : left + right;
  if (!magnitude)
    return 0;
  if (magnitude & 0x2000000U) {
    magnitude >>= 1;
    ++exponent;
  } else
    while (!(magnitude & 0x1000000U)) {
      magnitude <<= 1;
      --exponent;
    }
  if (exponent >= 255)
    return (a & COP1_SIGN) | COP1_MAX;
  if (exponent <= 0)
    return a & COP1_SIGN;
  /* Discard the guard bit instead of rounding to nearest; normalization may
   * have moved it, but never changes this profile's truncation rule. */
  return (a & COP1_SIGN) | ((uint32_t)exponent << 23) |
         ((magnitude >> 1) & 0x7fffffU);
}
/* opcode is the stable EE opcode ID (low byte discriminates these classes).
 * profile:1 compatible,2 fast,3 accurate. All profiles forbid contraction. */
COP1_INLINE void cop1_numeric(struct ReEmotionCop1ResultV1 *out,
                              uint32_t opcode, uint32_t fs, uint32_t ft,
                              uint32_t acc, uint32_t profile) {
  out->bits = 0;
  out->cause_mask = 0;
  out->cause_value = 0;
  out->sticky_set = 0;
  const uint32_t op = opcode & 255U, ou = COP1_O | COP1_U, id = COP1_I | COP1_D;
  if (op == 0x40) {
    out->bits = fs;
    return;
  } /* MOV */
  if (op == 0x01 || op == 0x49) {
    out->bits = op == 0x01 ? fs & ~COP1_SIGN : fs ^ COP1_SIGN;
    out->cause_mask = ou;
    return;
  }
  if (op == 0x8f) {
    out->cause_mask = COP1_C;
    return;
  }
  if (op == 0x97 || op == 0x98) {
    /* Signed-bit ordering compares encoded magnitudes without converting to
     * host NaNs. Return the selected original operand, preserving its bits. */
    const uint32_t a = fs & COP1_SIGN ? ~fs : fs ^ COP1_SIGN,
                   b = ft & COP1_SIGN ? ~ft : ft ^ COP1_SIGN;
    out->bits = (op == 0x97 ? a > b : a < b) ? fs : ft;
    out->cause_mask = ou;
    return;
  }
  const float a = cop1_input(fs), b = cop1_input(ft), c = cop1_input(acc);
  if (op == 0x12 || op == 0x13 || op == 0x14) {
    const int condition = op == 0x12 ? a == b : op == 0x13 ? a <= b : a < b;
    out->cause_mask = COP1_C;
    out->cause_value = condition ? COP1_C : 0;
    return;
  }
  if (op == 0x17) { /* CVT.W.S, checked before conversion */
    /* Out-of-range float-to-int casts are undefined in C. Saturate first;
     * the remaining cast truncates toward zero, independently of host rounding.
     */
    if (a >= 2147483648.0f)
      out->bits = 0x7fffffffU;
    else if (a <= -2147483648.0f)
      out->bits = 0x80000000U;
    else
      out->bits = (uint32_t)(int32_t)a;
    return;
  }
  if (op == 0x16) {
    int32_t integer;
    __builtin_memcpy(&integer, &fs, 4);
    out->bits = cop1_bits((float)integer);
    return;
  }
  if (op == 0x02 || op == 0x8c || op == 0x62 || op == 0x91) {
    const int subtract = op == 0x62 || op == 0x91;
    float value;
    if (profile == 3)
      value = cop1_float(cop1_guard_add(fs, subtract ? ft ^ COP1_SIGN : ft));
    else
      value = subtract ? a - b : a + b;
    cop1_finish(out, value,
                subtract ? (double)a - (double)b : (double)a + (double)b, ou);
    return;
  }
  if (op == 0x46 || op == 0x92) {
    cop1_finish(out, a * b, (double)a * (double)b, ou);
    return;
  }
  if (op == 0x1c) {
    /* Handle zero denominators before host division: the selected profile
     * produces finite saturation and explicit I/D flags rather than infinity.
     */
    if (cop1_zero(ft)) {
      out->bits = ((fs ^ ft) & COP1_SIGN) | COP1_MAX;
      out->cause_mask = id;
      out->cause_value = cop1_zero(fs) ? COP1_I : COP1_D;
      out->sticky_set = cop1_zero(fs) ? 1U << 6 : 1U << 5;
    } else
      cop1_finish(out, a / b, (double)a / (double)b, id);
    return;
  }
  if (op == 0x5d || op == 0x90) {
    if (cop1_zero(ft)) {
      out->bits = op == 0x5d ? ft & COP1_SIGN : (ft & COP1_SIGN) | COP1_MAX;
      out->cause_mask = id;
      if (op == 0x90) {
        out->cause_value = COP1_D;
        out->sticky_set = 1U << 5;
      }
      return;
    }
    const float root = __builtin_sqrtf(__builtin_fabsf(b));
    /* A negative radicand computes from its magnitude and reports Invalid.
     * RSQRT divides by the rounded single-precision root as a separate stage.
     */
    if (op == 0x5d)
      cop1_finish(out, root, __builtin_sqrt(__builtin_fabs((double)b)), id);
    else
      cop1_finish(out, a / root, (double)a / (double)root, id);
    if (ft & COP1_SIGN) {
      out->cause_value = COP1_I;
      out->sticky_set = 1U << 6;
    }
    return;
  }
  /* MADD/MSUB/MADDA/MSUBA: clamp and round product before ACC addition. */
  struct ReEmotionCop1ResultV1 product;
  cop1_finish(&product, a * b, (double)a * (double)b, ou);
  const float p = cop1_input(product.bits);
  const int subtract = op == 0x94 || op == 0x96;
  float value;
  if (profile == 3)
    value = cop1_float(cop1_guard_add(acc, subtract ? product.bits ^ COP1_SIGN
                                                    : product.bits));
  else
    value = subtract ? c - p : c + p;
  cop1_finish(out, value,
              subtract ? (double)c - (double)p : (double)c + (double)p, ou);
  out->cause_value |= product.cause_value;
  /* Product-stage flags survive even when the final ACC operation returns to
   * range; this sequence must not be contracted to a host fused multiply-add.
   */
  out->sticky_set |= product.sticky_set;
}
#undef COP1_INLINE
#endif
