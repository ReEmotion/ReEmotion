#ifndef REEMOTION_EE_INTEGER_H
#define REEMOTION_EE_INTEGER_H
#include "reemotion/runtime/ee_context.h"

/* Target-neutral scalar helpers shared with the interpreter. Unsigned raw
 * arithmetic makes accumulator wrap independent of host signed-overflow rules.
 */
static inline uint64_t reemotion_word_signed(uint32_t bits) {
  return (uint64_t)bits |
         ((bits & 0x80000000U) ? UINT64_C(0xffffffff00000000) : 0);
}
static inline uint32_t reemotion_leading_sign(uint32_t bits) {
  if (bits & 0x80000000U)
    bits = ~bits;
  return bits ? (uint32_t)__builtin_clz(bits) - 1 : 31;
}
static inline uint64_t reemotion_signed_product(uint32_t a, uint32_t b) {
  const int64_t x = (int64_t)(a & 0x7fffffffU) - (int64_t)(a & 0x80000000U);
  const int64_t y = (int64_t)(b & 0x7fffffffU) - (int64_t)(b & 0x80000000U);
  return (uint64_t)(x * y);
}
static inline uint64_t
reemotion_scalar_get(const struct ReEmotionEeContextV1 *c, uint32_t reg) {
  return reg ? (uint64_t)c->gpr[reg] : 0;
}
static inline void reemotion_scalar_put(struct ReEmotionEeContextV1 *c,
                                        uint32_t reg, uint64_t value) {
  if (reg)
    c->gpr[reg] = (c->gpr[reg] & ((ReEmotionB128)UINT64_MAX << 64)) | value;
}

/* Pure bit-pattern operations also serve conservative offline constant
 * propagation. Check overflow before extending or publishing any destination.
 * y is already sign-extended for immediate forms, including unsigned traps. */
static inline uint32_t reemotion_checked_arithmetic(uint32_t opcode, uint64_t x,
                                                    uint64_t y, uint64_t *out) {
  const uint32_t word =
      opcode == 0x01000072 || opcode == 0x01000169 || opcode == 0x0100016a;
  const uint32_t sub = opcode == 0x0100016a || opcode == 0x0100016d;
  if (word) {
    x = (uint32_t)x;
    y = (uint32_t)y;
  }
  const uint64_t sum = sub ? x - y : x + y;
  const uint64_t sign =
      word ? UINT64_C(0x80000000) : UINT64_C(0x8000000000000000);
  if (((sub ? (x ^ y) : ~(x ^ y)) & (x ^ sum)) & sign)
    return 2;
  *out = word ? reemotion_word_signed((uint32_t)sum) : sum;
  return 0;
}
static inline uint32_t reemotion_trap_condition(uint32_t opcode, uint64_t x,
                                                uint64_t y) {
  /* Flipping the sign bit gives unsigned ordering of signed B64 values,
   * without implementation-defined unsigned-to-signed conversion. */
  const uint64_t a = x ^ UINT64_C(0x8000000000000000);
  const uint64_t b = y ^ UINT64_C(0x8000000000000000);
  switch (opcode) {
  case 0x01000177:
  case 0x0100017c:
    return a >= b; /* TGE/TGEI */
  case 0x01000178:
  case 0x0100017d:
    return x >= y;
  case 0x01000179:
  case 0x0100017e:
    return a < b;
  case 0x0100017a:
  case 0x0100017f:
    return x < y;
  case 0x0100017b:
  case 0x01000181:
    return x != y;
  default:
    return x == y; /* TEQ/TEQI */
  }
}

/* Decoded, validated operands only. No PC advancement or Runtime call occurs
 * here. A nonzero status leaves every architectural field unchanged. */
static inline uint32_t reemotion_integer_effect(struct ReEmotionEeContextV1 *c,
                                                uint32_t opcode, uint32_t d,
                                                uint32_t s, uint32_t t,
                                                uint64_t immediate) {
  const uint64_t x = reemotion_scalar_get(c, s), y = reemotion_scalar_get(c, t);
  uint64_t value = 0;
  switch (opcode) {
  case 0x01000075: /* BREAK requests exception routing without retirement. */
    return 2;
  case 0x01000072:
  case 0x01000169:
  case 0x0100016a:
  case 0x0100016b:
  case 0x0100016c:
  case 0x0100016d: {
    const uint64_t rhs =
        opcode == 0x01000072 || opcode == 0x0100016c
            ? (uint64_t)(uint16_t)immediate |
                  ((immediate & 0x8000) ? UINT64_C(0xffffffffffff0000) : 0)
            : y;
    if (reemotion_checked_arithmetic(opcode, x, rhs, &value))
      return 2;
    break;
  }
  case 0x0100006b:
  case 0x01000177:
  case 0x01000178:
  case 0x01000179:
  case 0x0100017a:
  case 0x0100017b:
    return reemotion_trap_condition(opcode, reemotion_scalar_get(c, d), x) ? 2
                                                                           : 0;
  case 0x0100017c:
  case 0x0100017d:
  case 0x0100017e:
  case 0x0100017f:
  case 0x01000180:
  case 0x01000181:
    return reemotion_trap_condition(opcode, reemotion_scalar_get(c, d),
                                    immediate)
               ? 2
               : 0;
  default: {
    if (!(c->state_features & 2))
      return 3;
    uint64_t *lo = &c->lo0, *hi = &c->hi0;
    switch (opcode) {
    case 0x0100003e:
      value = *hi;
      break;
    case 0x0100003f:
      value = *lo;
      break;
    case 0x0100007e:
      *hi = reemotion_scalar_get(c, d);
      return 0;
    case 0x01000045:
      *lo = reemotion_scalar_get(c, d);
      return 0;
    case 0x01000047:
    case 0x01000048: {
      uint64_t product =
          opcode == 0x01000048
              ? (uint64_t)(uint32_t)x * (uint32_t)y
              : reemotion_signed_product((uint32_t)x, (uint32_t)y);
      *lo = reemotion_word_signed((uint32_t)product);
      *hi = reemotion_word_signed((uint32_t)(product >> 32));
      value = *lo;
      break;
    }
    case 0x0100001b:
    case 0x0100001d: {
      /* Zero and INT_MIN/-1 never reach host division. DIV operands occupy
       * d/s in the two-operand schema; there is no GPR destination. */
      const uint32_t dividend = (uint32_t)reemotion_scalar_get(c, d);
      const uint32_t divisor = (uint32_t)x;
      const uint32_t unsign = opcode == 0x0100001d;
      uint32_t q, r;
      if (!divisor) {
        q = !unsign && (dividend & 0x80000000U) ? 1 : UINT32_MAX;
        r = dividend;
      } else if (!unsign && dividend == 0x80000000U && divisor == UINT32_MAX) {
        q = dividend;
        r = 0;
      } else if (unsign) {
        q = dividend / divisor;
        r = dividend % divisor;
      } else {
        const int64_t a = (int64_t)dividend -
                          ((dividend & 0x80000000U) ? INT64_C(0x100000000) : 0);
        const int64_t b = (int64_t)divisor -
                          ((divisor & 0x80000000U) ? INT64_C(0x100000000) : 0);
        q = (uint32_t)(a / b);
        r = (uint32_t)(a % b);
      }
      *lo = reemotion_word_signed(q);
      *hi = reemotion_word_signed(r);
      return 0;
    }
    default:
      return 3;
    }
  }
  }
  reemotion_scalar_put(c, d, value);
  return 0;
}
#endif
