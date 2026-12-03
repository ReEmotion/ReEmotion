#ifndef REEMOTION_VU_SIMD_H
#define REEMOTION_VU_SIMD_H

/* Private arithmetic values only. Pointer/scalar helper signatures keep the
 * portable template independent of the host's vector calling convention. */
typedef float ReEmotionVuFloat4 __attribute__((vector_size(16)));
typedef double ReEmotionVuDouble4 __attribute__((vector_size(32)));

VU_INLINE int vu_simd_arithmetic(uint32_t op) {
  return op == REEMOTION_VU_ADD || op == REEMOTION_VU_SUB ||
         op == REEMOTION_VU_MUL || op == REEMOTION_VU_ADDA ||
         op == REEMOTION_VU_SUBA || op == REEMOTION_VU_MULA ||
         op == REEMOTION_VU_MADD || op == REEMOTION_VU_MSUB ||
         op == REEMOTION_VU_MADDA || op == REEMOTION_VU_MSUBA ||
         op == REEMOTION_VU_OPMULA || op == REEMOTION_VU_OPMSUB;
}

VU_INLINE void vu_numeric4(uint32_t *values, uint32_t *mac, uint32_t *sticky,
                           uint32_t op, const uint32_t *a, const uint32_t *b,
                           const uint32_t *acc, uint32_t mask) {
  ReEmotionVuFloat4 x, y, result;
  for (uint32_t c = 0; c < 4; ++c) {
    /* Inactive operands are zero before arithmetic, not merely masked at
     * writeback: unused lanes must not raise host floating-point exceptions. */
    x[c] = vu_float(vu_normalize(a[c]));
    y[c] = vu_float(vu_normalize(b[c]));
  }
  ReEmotionVuDouble4 wx = __builtin_convertvector(x, ReEmotionVuDouble4);
  ReEmotionVuDouble4 wy = __builtin_convertvector(y, ReEmotionVuDouble4);
  ReEmotionVuDouble4 wide;
  if (op == REEMOTION_VU_ADD || op == REEMOTION_VU_ADDA) {
    result = x + y;
    wide = wx + wy;
  } else if (op == REEMOTION_VU_SUB || op == REEMOTION_VU_SUBA) {
    result = x - y;
    wide = wx - wy;
  } else {
    result = x * y;
    wide = wx * wy;
  }
  struct ReEmotionVuNumericV1 lanes[4];
  for (uint32_t c = 0; c < 4; ++c)
    vu_finish(&lanes[c], result[c], wide[c]);
  if (op == REEMOTION_VU_MADD || op == REEMOTION_VU_MADDA ||
      op == REEMOTION_VU_MSUB || op == REEMOTION_VU_MSUBA) {
    ReEmotionVuFloat4 product, accumulator;
    for (uint32_t c = 0; c < 4; ++c) {
      if (mask & (8u >> c))
        *sticky |= lanes[c].flags;
      product[c] = vu_float(lanes[c].bits);
      accumulator[c] = vu_float(vu_normalize(acc[c]));
    }
    /* Preserve binary32 product rounding/normalization and its sticky flags
     * before the ACC stage. No contraction or reassociation is permitted. */
    wx = __builtin_convertvector(accumulator, ReEmotionVuDouble4);
    wy = __builtin_convertvector(product, ReEmotionVuDouble4);
    if (op == REEMOTION_VU_MSUB || op == REEMOTION_VU_MSUBA) {
      result = accumulator - product;
      wide = wx - wy;
    } else {
      result = accumulator + product;
      wide = wx + wy;
    }
    for (uint32_t c = 0; c < 4; ++c)
      vu_finish(&lanes[c], result[c], wide[c]);
  }
  for (uint32_t c = 0; c < 4; ++c)
    if (mask & (8u >> c)) {
      values[c] = lanes[c].bits;
      *sticky |= lanes[c].flags;
      for (uint32_t flag = 0; flag < 4; ++flag)
        *mac |= ((lanes[c].flags >> flag) & 1u) << (flag * 4 + 3 - c);
    }
}

#endif
