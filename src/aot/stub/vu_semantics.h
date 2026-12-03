#ifndef REEMOTION_VU_SEMANTICS_H
#define REEMOTION_VU_SEMANTICS_H
#include "../../ps2/vu_control.h"
#include "reemotion/runtime/vu_state.h"
/* Shared restricted VU0/VU1 semantics. Ordinary inline: offline optimization
 * decides. */
#define VU_INLINE static inline
VU_INLINE uint32_t vu_normalize(uint32_t bits) {
  /* Experimental arithmetic profile only; LQ/SQ and register moves keep raw
   * bits. VU flags are defined separately from COP1's cause/sticky fields. */
  uint32_t exponent = bits & 0x7f800000u;
  if (!exponent)
    return bits & 0x80000000u;
  return exponent == 0x7f800000u ? (bits & 0x80000000u) | 0x7f7fffffu : bits;
}
VU_INLINE float vu_float(uint32_t bits) {
  float f;
  __builtin_memcpy(&f, &bits, 4);
  return f;
}
VU_INLINE uint32_t vu_bits(float f) {
  uint32_t bits;
  __builtin_memcpy(&bits, &f, 4);
  return bits;
}
VU_INLINE uint32_t vu_vf(const struct ReEmotionVuStateV7 *s, uint32_t r,
                         uint32_t c) {
  /* VF00 is architectural (0,0,0,1), regardless of stale backing contents.
   * Raw reads use this rule before masks or broadcast choose their lanes. */
  return r ? s->vf[r][c] : (c == 3 ? 0x3f800000u : 0);
}
VU_INLINE uint32_t vu_vi(const struct ReEmotionVuStateV7 *s, uint32_t r) {
  return r ? s->vi[r] : 0;
}
struct ReEmotionVuNumericV1 {
  uint32_t bits, flags;
};
VU_INLINE int vu_unary(uint32_t op) {
  return op == REEMOTION_VU_ABS || op == REEMOTION_VU_FTOI ||
         op == REEMOTION_VU_ITOF;
}
VU_INLINE int vu_outer(uint32_t op) {
  return op == REEMOTION_VU_OPMULA || op == REEMOTION_VU_OPMSUB;
}
VU_INLINE int vu_upper_flags(uint32_t op) {
  return op && !vu_unary(op) && op != REEMOTION_VU_MAX &&
         op != REEMOTION_VU_MINI && op != REEMOTION_VU_CLIP;
}
VU_INLINE uint32_t vu_convert(uint32_t op, uint32_t bits, uint32_t shift) {
  if (op == REEMOTION_VU_ABS)
    return bits & 0x7fffffffu;
  if (op == REEMOTION_VU_FTOI) {
    // Normalize only floating inputs. Power-of-two scaling is exact in this
    // double range; guard before fptosi so LLVM never receives poison/UB.
    double value = (double)vu_float(vu_normalize(bits)) *
                   (double)vu_float((127u + shift) << 23);
    if (value >= 2147483648.0)
      return 0x7fffffffu;
    if (value <= -2147483648.0)
      return 0x80000000u;
    return (uint32_t)(int32_t)value;
  }
  int32_t fixed;
  __builtin_memcpy(&fixed, &bits, 4);
  // ITOF reads every raw signed32 bit, not an arithmetic-normalized float.
  // The selected nearest binary32 conversion precedes exact power scaling.
  return vu_bits((float)fixed * vu_float((127u - shift) << 23));
}
VU_INLINE uint32_t vu_select(uint32_t op, uint32_t a, uint32_t b) {
  // EE extended encodings and subnormals remain ordered raw magnitudes. No
  // host NaN comparison or arithmetic normalization may alter the winner.
  uint32_t ka = a & 0x80000000u ? ~a : a ^ 0x80000000u;
  uint32_t kb = b & 0x80000000u ? ~b : b ^ 0x80000000u;
  return (op == REEMOTION_VU_MAX ? ka > kb : ka < kb) ? a : b;
}
VU_INLINE void vu_finish(struct ReEmotionVuNumericV1 *out, float f,
                         double wide) {
  /* The wide intermediate diagnoses range loss while the stored result uses
   * host single precision. This is not full EE/VU hardware bit emulation. */
  uint32_t raw = vu_bits(f);
  double a = __builtin_fabs(wide);
  uint32_t under = a != 0 && a < (double)0x1p-126f;
  uint32_t over = a > (double)0x1.fffffep127f;
  out->bits = vu_normalize(raw);
  uint32_t zero = !(out->bits & 0x7fffffffu);
  uint32_t sign = !zero && (out->bits >> 31);
  out->flags = zero | (sign << 1) | (under << 2) | (over << 3);
}
VU_INLINE void vu_numeric(struct ReEmotionVuNumericV1 *out, uint32_t op,
                          uint32_t a, uint32_t b, uint32_t acc,
                          uint32_t *sticky) {
  float x = vu_float(vu_normalize(a)), y = vu_float(vu_normalize(b));
  if (op == REEMOTION_VU_ADD || op == REEMOTION_VU_ADDA)
    vu_finish(out, x + y, (double)x + (double)y);
  else if (op == REEMOTION_VU_SUB || op == REEMOTION_VU_SUBA)
    vu_finish(out, x - y, (double)x - (double)y);
  else {
    vu_finish(out, x * y, (double)x * (double)y);
    if (op == REEMOTION_VU_MADD || op == REEMOTION_VU_MADDA ||
        op == REEMOTION_VU_MSUB || op == REEMOTION_VU_MSUBA) {
      /* Product normalization and rounding precede the ACC add. Do not fuse
       * these stages: the profile retains their separate results and flags. */
      *sticky |= out->flags;
      float product = vu_float(out->bits), c = vu_float(vu_normalize(acc));
      if (op == REEMOTION_VU_MSUB || op == REEMOTION_VU_MSUBA)
        vu_finish(out, c - product, (double)c - (double)product);
      else
        vu_finish(out, c + product, (double)c + (double)product);
    }
  }
  *sticky |= out->flags;
}
#ifdef REEMOTION_VU_NATIVE_SIMD
#include "vu_simd.h"
#endif
VU_INLINE int vu_acc_write(uint32_t op) {
  return op == REEMOTION_VU_MULA || op == REEMOTION_VU_MADDA ||
         op == REEMOTION_VU_ADDA || op == REEMOTION_VU_SUBA ||
         op == REEMOTION_VU_MSUBA || op == REEMOTION_VU_OPMULA;
}
VU_INLINE int vu_integer(uint32_t op) {
  return (op >= REEMOTION_VU_IADD && op <= REEMOTION_VU_IOR) ||
         op == REEMOTION_VU_ISUBIU;
}
VU_INLINE int vu_integer_load(uint32_t op) {
  return op == REEMOTION_VU_ILW || op == REEMOTION_VU_ILWR;
}
VU_INLINE int vu_integer_store(uint32_t op) {
  return op == REEMOTION_VU_ISW || op == REEMOTION_VU_ISWR;
}
VU_INLINE int vu_update_address(uint32_t op) {
  return op >= REEMOTION_VU_LQI && op <= REEMOTION_VU_SQD;
}
VU_INLINE int vu_load(uint32_t op) {
  return op == REEMOTION_VU_LQ || op == REEMOTION_VU_LQI ||
         op == REEMOTION_VU_LQD;
}
VU_INLINE int vu_store(uint32_t op) {
  return op == REEMOTION_VU_SQ || op == REEMOTION_VU_SQI ||
         op == REEMOTION_VU_SQD;
}
VU_INLINE int vu_control(uint32_t op) {
  return op >= REEMOTION_VU_B && op <= REEMOTION_VU_JALR;
}
VU_INLINE int vu_fdiv(uint32_t op) {
  return op >= REEMOTION_VU_DIV && op <= REEMOTION_VU_RSQRT;
}
VU_INLINE int vu_flag_read(uint32_t op) {
  return (op >= REEMOTION_VU_FCAND && op <= REEMOTION_VU_FCGET) ||
         (op >= REEMOTION_VU_FMAND && op <= REEMOTION_VU_FSOR);
}
VU_INLINE uint32_t vu_clip_result(const struct ReEmotionVuStateV7 *s,
                                  uint32_t fs, uint32_t ft) {
  // Compare raw magnitudes, including exponent255 extended finite values.
  // Exponent-zero operands are zero: they cannot clip another zero operand.
  uint32_t bound = vu_vf(s, ft, 3) & 0x7fffffffu;
  if (!(bound & 0x7f800000u))
    bound = 0x007fffffu;
  uint32_t flags = 0;
  for (uint32_t c = 0; c < 3; ++c) {
    uint32_t raw = vu_vf(s, fs, c);
    if ((raw & 0x7fffffffu) > bound)
      flags |= 1u << (c * 2 + (raw >> 31));
  }
  return ((s->clip_working << 6) | flags) & 0xffffffu;
}
VU_INLINE uint32_t vu_flag_result(const struct ReEmotionVuStateV7 *s,
                                  const struct ReEmotionVuOperationV1 *l) {
  uint32_t op = l->opcode, imm = (uint32_t)l->immediate;
  uint32_t clip = s->clip & 0xffffffu, mac = s->mac & 0xffffu;
  uint32_t status = s->status & 0xfffu, vi = vu_vi(s, l->source);
  switch (op) {
  case REEMOTION_VU_FCAND:
    return (clip & imm) != 0;
  case REEMOTION_VU_FCEQ:
    return clip == imm;
  case REEMOTION_VU_FCOR:
    return (clip | imm) == 0xffffffu;
  case REEMOTION_VU_FCGET:
    return clip & 0xfffu;
  case REEMOTION_VU_FMAND:
    return mac & vi;
  case REEMOTION_VU_FMEQ:
    return mac == vi;
  case REEMOTION_VU_FMOR:
    return mac | vi;
  case REEMOTION_VU_FSAND:
    return status & imm;
  case REEMOTION_VU_FSEQ:
    return status == imm;
  default:
    return status | imm;
  }
}
VU_INLINE void vu_fdiv_result(uint32_t *bits, uint32_t *flags, uint32_t op,
                              uint32_t a, uint32_t b) {
  float x = vu_float(vu_normalize(a)), y = vu_float(vu_normalize(b));
  uint32_t sign = (a ^ b) & 0x80000000u;
  *flags = 0;
  if (op == REEMOTION_VU_SQRT) {
    *flags = y < 0 ? 0x10u : 0;
    *bits = vu_normalize(vu_bits(__builtin_sqrtf(__builtin_fabsf(y))));
  } else if (y == 0) {
    // Deliberately selected exceptional results, not IEEE NaNs/infinities.
    // RSQRT0/0 follows the inspected PCSX2 policy (signed zero, D+I).
    *flags = x == 0 ? 0x10u : 0x20u;
    if (op == REEMOTION_VU_RSQRT)
      *flags |= 0x20u;
    *bits = sign | ((op == REEMOTION_VU_RSQRT && x == 0) ? 0 : 0x7f7fffffu);
  } else {
    if (op == REEMOTION_VU_RSQRT) {
      *flags = y < 0 ? 0x10u : 0;
      // Round root to binary32 before division. Do not replace this with a
      // reciprocal-root multiply, reassociation or hardware-exact claims.
      y = __builtin_sqrtf(__builtin_fabsf(y));
    }
    *bits = vu_normalize(vu_bits(x / y));
  }
}
VU_INLINE void vu_publish_q(struct ReEmotionVuStateV7 *s) {
  s->scalar_q = s->q_pending;
  // FDIV updates current D/I only. Preserve FMAC flags and accumulate sticky
  // D/I at publication, even if a later issue occurs in the same pair.
  s->status = (s->status & ~0x30u) | s->q_flags | (s->q_flags << 6);
  s->q_pending = s->q_ready = s->q_flags = 0;
}
VU_INLINE int vu_writes_vf(uint32_t op) {
  return vu_load(op) || op == REEMOTION_VU_MOVE || op == REEMOTION_VU_MR32 ||
         op == REEMOTION_VU_MFIR || op == REEMOTION_VU_RGET ||
         op == REEMOTION_VU_RNEXT;
}
VU_INLINE int vu_discard_lower(const struct ReEmotionVuOperationV1 *u,
                               const struct ReEmotionVuOperationV1 *l) {
  /* Arbitration is per register, not per lane (VU manual section 3.4.3).
   * A masked upper VF write cancels the entire competing lower VF result,
   * including lower lanes outside the upper mask. ACC and stores do not
   * participate in VF destination arbitration. */
  return u->opcode && !vu_acc_write(u->opcode) && u->destination && u->mask &&
         vu_writes_vf(l->opcode) && l->mask && u->destination == l->destination;
}
VU_INLINE uint32_t vu_branch_vi(const struct ReEmotionVuStateV7 *s,
                                uint32_t reg, uint32_t wait) {
  /* Only conditional control observes the older value. Ordinary VI consumers
   * and indirect branches use forwarding; a source stall resolves the branch
   * delay. The oldest available snapshot avoids inventing pre-entry values. */
  if (reg && !wait && s->vi_branch_ready[reg]) {
    uint32_t oldest = (s->vi_history_cursor + 4 - s->vi_history_count) & 3;
    return s->vi_history[oldest][reg];
  }
  return vu_vi(s, reg);
}
VU_INLINE uint32_t vu_control_target(const struct ReEmotionVuStateV7 *s,
                                     const struct ReEmotionVuOperationV1 *l,
                                     uint32_t wait) {
  /* VI arithmetic uses raw16 equality but signed16 ordering. Expanding the
   * sign explicitly keeps comparisons independent of host narrowing casts.
   * Indirect addresses use pair indices; direct displacements are imm11*8. */
  uint32_t conditional =
      l->opcode >= REEMOTION_VU_IBEQ && l->opcode <= REEMOTION_VU_IBGEZ;
  uint32_t a =
      conditional ? vu_branch_vi(s, l->source, wait) : vu_vi(s, l->source);
  uint32_t b = conditional ? vu_branch_vi(s, l->target, wait) : 0, taken = 1;
  int32_t signed_a = (int32_t)a - ((a & 0x8000u) ? 65536 : 0);
  switch (l->opcode) {
  case REEMOTION_VU_IBEQ:
    taken = a == b;
    break;
  case REEMOTION_VU_IBNE:
    taken = a != b;
    break;
  case REEMOTION_VU_IBLTZ:
    taken = signed_a < 0;
    break;
  case REEMOTION_VU_IBGTZ:
    taken = signed_a > 0;
    break;
  case REEMOTION_VU_IBLEZ:
    taken = signed_a <= 0;
    break;
  case REEMOTION_VU_IBGEZ:
    taken = signed_a >= 0;
    break;
  }
  if (l->opcode == REEMOTION_VU_JR || l->opcode == REEMOTION_VU_JALR)
    return a * 8;
  return taken ? s->micro_pc + 8 + (uint32_t)l->immediate * 8
               : s->micro_pc + 16;
}
VU_INLINE int vu_state_valid_unit(const struct ReEmotionVuStateV7 *s,
                                  uint32_t unit) {
  if (unit > 1)
    return 0;
  const uint32_t capacity =
      unit ? REEMOTION_VU1_MEMORY_BYTES : REEMOTION_VU0_MEMORY_BYTES;
  /* Validate resumable control before array access or counter updates. Pending
   * branch and pending E cannot coexist under this profile; completed is a
   * distinct state rather than an instruction at the end of MicroMem. */
  if (s->end_pending > 2 || s->branch_pending > 1 || (s->micro_pc & 7) ||
      s->micro_pc > capacity)
    return 0;
  if (s->end_pending && s->branch_pending)
    return 0;
  if (s->branch_pending) {
    /* Pending state identifies exactly the captured branch's next pair.
     * A stale target without pending control is invalid, not another entry. */
    if ((s->branch_pc & 7) || s->branch_pc > capacity - 16 ||
        s->micro_pc != s->branch_pc + 8 || (s->branch_target & 7) ||
        s->branch_target > capacity - 8)
      return 0;
  } else if (s->branch_pc || s->branch_target)
    return 0;
  if (s->vi_history_count > 4 || s->vi_history_cursor > 3 ||
      (s->vi_history_count < 4 &&
       s->vi_history_cursor != s->vi_history_count) ||
      s->history_reserved[0] || s->history_reserved[1])
    return 0;
  for (uint32_t i = 0; i < 3; ++i)
    if (s->scalar_reserved[i] || s->random_reserved[i])
      return 0;
  if (s->scalar_r & ~0x7fffffu)
    return 0;
  if (s->q_ready > 12 || (s->q_flags & ~0x30u) ||
      (!s->q_ready && (s->q_pending || s->q_flags)))
    return 0;
  if (s->flag_count > 3 || s->flag_reserved || (s->clip & ~0xffffffu) ||
      (s->clip_working & ~0xffffffu))
    return 0;
  uint32_t working_clip = s->clip;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t *f = s->flag_pending[i];
    if (i >= s->flag_count) {
      for (uint32_t c = 0; c < 5; ++c)
        if (f[c])
          return 0;
    } else if (!f[3] || (f[3] & ~7u) || !f[4] || f[4] > 3 ||
               (i && f[4] <= s->flag_pending[i - 1][4]) || (f[0] & ~0xffffu) ||
               (f[1] & ~0xfcfu) || (f[2] & ~0xffffffu) ||
               (!(f[3] & 1) && f[0]) || (!(f[3] & 1) && (f[1] & 15u)) ||
               (!(f[3] & 2) && (f[1] & 0xc00u)) || (!(f[3] & 3) && f[1]) ||
               (!(f[3] & 4) && f[2]))
      return 0;
    if (i < s->flag_count && (f[3] & 4))
      working_clip = f[2];
  }
  if (s->clip_working != working_clip)
    return 0;
  for (uint32_t i = 0; i < 4; ++i)
    if (s->vi_history[i][0])
      return 0;
  for (uint32_t i = 0; i < 16; ++i)
    /* Upper bounds keep persisted readiness meaningful across native and IR
     * blocks. Unknown pipeline encodings cannot be smuggled in as counters. */
    if (s->reserved[i] || s->vi_branch_ready[i] > 1 || s->vi_ready[i] > 3 ||
        (s->vi_branch_ready[i] && !s->vi_history_count))
      return 0;
  for (uint32_t r = 0; r < 32; ++r)
    for (uint32_t c = 0; c < 4; ++c)
      if (s->vf_ready[r][c] > 3)
        return 0;
  for (uint32_t c = 0; c < 4; ++c)
    if (s->acc_ready[c] > 3)
      return 0;
  return 1;
}
VU_INLINE int vu_state_valid(const struct ReEmotionVuStateV7 *s) {
  return vu_state_valid_unit(s, 0);
}
VU_INLINE uint32_t vu_wait_vf(const struct ReEmotionVuStateV7 *s, uint32_t reg,
                              uint32_t lane) {
  return reg ? s->vf_ready[reg][lane] : 0;
}
VU_INLINE uint32_t vu_wait_vi(const struct ReEmotionVuStateV7 *s,
                              uint32_t reg) {
  return reg ? s->vi_ready[reg] : 0;
}
VU_INLINE uint32_t vu_max_wait(uint32_t a, uint32_t b) { return a > b ? a : b; }
VU_INLINE uint32_t vu_pair_wait(const struct ReEmotionVuStateV7 *s,
                                const struct ReEmotionVuOperationV1 *u,
                                const struct ReEmotionVuOperationV1 *l) {
  /* Both issue units stall together on a source dependency. Only selected
   * source lanes participate; WAW destinations and ACC forwarding do not
   * create waits. The functional values already hold the produced result. */
  uint32_t wait = 0;
  if (u->opcode)
    for (uint32_t c = 0; c < 4; ++c)
      if (u->mask & (8u >> c)) {
        wait = vu_max_wait(
            wait,
            vu_wait_vf(s, u->source, vu_outer(u->opcode) ? (c + 1) % 3 : c));
        if (!vu_unary(u->opcode) && u->component < REEMOTION_VU_COMPONENT_I)
          wait = vu_max_wait(wait, vu_wait_vf(s, u->target,
                                              vu_outer(u->opcode) ? (c + 2) % 3
                                              : u->component < 4  ? u->component
                                                                  : c));
      }
  uint32_t op = l->opcode;
  // Q consumers never interlock. Only a new producer or WAITQ waits for FDIV;
  // both halves see the previous result if that wait publishes it before issue.
  if (vu_fdiv(op) || op == REEMOTION_VU_WAITQ)
    wait = vu_max_wait(wait, s->q_ready);
  if (vu_fdiv(op)) {
    if (op != REEMOTION_VU_SQRT)
      wait = vu_max_wait(wait, vu_wait_vf(s, l->source, l->component));
    wait = vu_max_wait(wait, vu_wait_vf(s, l->target, (uint32_t)l->immediate));
  }
  if (vu_load(op) || vu_store(op) || vu_integer_load(op) ||
      vu_integer_store(op) || op == REEMOTION_VU_MFIR || vu_integer(op) ||
      vu_control(op) || (op >= REEMOTION_VU_FMAND && op <= REEMOTION_VU_FMOR))
    wait = vu_max_wait(wait, vu_wait_vi(s, l->source));
  if ((op >= REEMOTION_VU_IADD && op <= REEMOTION_VU_IOR &&
       op != REEMOTION_VU_IADDI && op != REEMOTION_VU_IADDIU) ||
      op == REEMOTION_VU_IBEQ || op == REEMOTION_VU_IBNE)
    wait = vu_max_wait(wait, vu_wait_vi(s, l->target));
  if (op == REEMOTION_VU_MTIR || op == REEMOTION_VU_RINIT ||
      op == REEMOTION_VU_RXOR)
    wait = vu_max_wait(wait, vu_wait_vf(s, l->source, l->component));
  if (vu_integer_store(op))
    wait = vu_max_wait(wait, vu_wait_vi(s, l->destination));
  for (uint32_t c = 0; c < 4; ++c)
    if (l->mask & (8u >> c)) {
      if (vu_store(op))
        wait = vu_max_wait(wait, vu_wait_vf(s, l->destination, c));
      if (op == REEMOTION_VU_MOVE || op == REEMOTION_VU_MR32)
        wait = vu_max_wait(
            wait, vu_wait_vf(s, l->source,
                             op == REEMOTION_VU_MR32 ? (c + 1) & 3 : c));
    }
  return wait;
}
/* 0 accepted; 2 unsupported. Validation is observational: even unavailable
 * control forms must not age dependencies or partially commit either half. */
VU_INLINE uint32_t vu_validate_pair(const struct ReEmotionVuStateV7 *s,
                                    const struct ReEmotionVuOperationV1 *u,
                                    const struct ReEmotionVuOperationV1 *l,
                                    uint32_t end, uint32_t unit,
                                    const struct ReEmotionVuVifInputs *vif) {
  const uint32_t capacity =
      unit ? REEMOTION_VU1_MEMORY_BYTES : REEMOTION_VU0_MEMORY_BYTES;
  if (l->opcode == REEMOTION_VU_XGKICK)
    return 2; /* Runtime interpreter capability only. */
  if (!vu_state_valid_unit(s, unit) || s->end_pending > 1 ||
      s->micro_pc > capacity - 8)
    return 2;
  if (end && s->micro_pc > capacity - 16)
    return 2;
  if (s->end_pending &&
      (end || !reemotion_vu_end_slot_lower_supported(l->opcode)))
    return 2;
  if (s->branch_pending && (end || vu_control(l->opcode)))
    return 2;
  if ((l->opcode == REEMOTION_VU_XTOP || l->opcode == REEMOTION_VU_XITOP) &&
      (!vif || (l->opcode == REEMOTION_VU_XTOP && !unit)))
    return 2;
  // The manual leaves zero/multiple-component integer loads undefined. Do not
  // choose an emulator-specific lane or age dependencies before rejecting it.
  if (vu_integer_load(l->opcode) && (!l->mask || (l->mask & (l->mask - 1))))
    return 2;
  if ((vu_load(l->opcode) || vu_store(l->opcode) ||
       vu_integer_load(l->opcode) || vu_integer_store(l->opcode)) &&
      l->mask) {
    uint32_t address = vu_vi(s, l->source) + (uint32_t)l->immediate;
    if ((l->opcode == REEMOTION_VU_LQD || l->opcode == REEMOTION_VU_SQD) &&
        l->source)
      --address;
    // Byte address bit14 selects the unimplemented VU1 register window in
    // VU0. Reject it before aging/VI updates rather than aliasing DataMem.
    if (!unit && (address & 0x400u))
      return 2;
  }
  if (vu_control(l->opcode)) {
    if (end || s->end_pending || s->micro_pc > capacity - 16)
      return 2;
    /* Predict the observation after any source wait without mutating history.
     * A rejected destination must leave both issued halves untouched. */
    uint32_t wait = vu_pair_wait(s, u, l);
    if (vu_control_target(s, l, wait) > capacity - 8)
      return 2;
  }
  return 0;
}
/* Keep helper signatures in the portable stub's scalar32 ABI. Narrow only at
 * the checked counter store, avoiding target-dependent small-integer
 * attributes. */
VU_INLINE uint32_t vu_age(uint32_t ready, uint32_t elapsed) {
  return ready > elapsed ? ready - elapsed : 0;
}
VU_INLINE void vu_record_vi(struct ReEmotionVuStateV7 *s) {
  /* A ring saves one pre-issue image per logical step, without shifting four
   * rows or retaining an unbounded consecutive-write chain. */
  uint32_t slot = s->vi_history_cursor;
  for (uint32_t r = 0; r < 16; ++r)
    s->vi_history[slot][r] = (uint16_t)vu_vi(s, r);
  s->vi_history_cursor = (slot + 1) & 3;
  if (s->vi_history_count < 4)
    ++s->vi_history_count;
}
VU_INLINE void vu_flag_step(struct ReEmotionVuStateV7 *s) {
  for (uint32_t i = 0; i < s->flag_count; ++i)
    --s->flag_pending[i][4];
  if (!s->flag_count || s->flag_pending[0][4])
    return;
  const uint32_t *f = s->flag_pending[0];
  // FMAC changes current Z/S/U/O and ORs sticky deltas at publication. FSSET
  // replaces only sticky bits, so pending FDIV D/I is never overwritten by a
  // stale whole-status snapshot. Paired FSSET suppresses FMAC's sticky delta.
  if (f[3] & 1) {
    s->mac = f[0];
    s->status = (s->status & ~15u) | (f[1] & 15u);
    if (!(f[3] & 2))
      s->status |= f[1] & 0x3c0u;
  }
  if (f[3] & 2)
    s->status = (s->status & ~0xfc0u) | (f[1] & 0xfc0u);
  if (f[3] & 4)
    s->clip = f[2];
  --s->flag_count;
  for (uint32_t i = 0; i < s->flag_count; ++i)
    for (uint32_t c = 0; c < 5; ++c)
      s->flag_pending[i][c] = s->flag_pending[i + 1][c];
  for (uint32_t c = 0; c < 5; ++c)
    s->flag_pending[s->flag_count][c] = 0;
}
VU_INLINE void vu_queue_flags(struct ReEmotionVuStateV7 *s, uint32_t mac,
                              uint32_t status, uint32_t clip, uint32_t kind) {
  if (!kind)
    return;
  uint32_t *f = s->flag_pending[s->flag_count++];
  f[0] = mac;
  f[1] = status;
  f[2] = clip;
  f[3] = kind;
  f[4] = 3;
}
VU_INLINE void vu_advance(struct ReEmotionVuStateV7 *s, uint32_t elapsed) {
  /* Wait steps also move the conditional VI observation window. Record the
   * unchanged working values once per step; elapsed is bounded by readiness. */
  for (uint32_t step = 0; step < elapsed; ++step) {
    vu_record_vi(s);
    // Publish in step order, including waits. If FDIV and flag writers finish
    // together, FMAC/setter publication precedes FDIV, as in the reference
    // pipeline flush; later D/I therefore remains visible and sticky.
    vu_flag_step(s);
    if (s->q_ready && !--s->q_ready)
      vu_publish_q(s);
  }
  /* Advance only internal availability. No host wait, extra guest retirement
   * or EE timer publication is implied. Pending Q may become visible here;
   * ordinary working values and device memory are unchanged.
   * Saturating subtraction preserves unrelated cross-block dependencies. */
  for (uint32_t r = 0; r < 32; ++r)
    for (uint32_t c = 0; c < 4; ++c)
      s->vf_ready[r][c] = vu_age(s->vf_ready[r][c], elapsed);
  for (uint32_t c = 0; c < 4; ++c)
    s->acc_ready[c] = vu_age(s->acc_ready[c], elapsed);
  for (uint32_t r = 0; r < 16; ++r) {
    s->vi_ready[r] = vu_age(s->vi_ready[r], elapsed);
    s->vi_branch_ready[r] = vu_age(s->vi_branch_ready[r], elapsed);
  }
}
VU_INLINE void vu_tick(struct ReEmotionVuStateV7 *s) { vu_advance(s, 1); }
VU_INLINE uint32_t vu_apply_pair_unit(uint8_t *data,
                                      struct ReEmotionVuStateV7 *s,
                                      const struct ReEmotionVuOperationV1 *u,
                                      const struct ReEmotionVuOperationV1 *l,
                                      uint32_t end, uint32_t unit,
                                      const struct ReEmotionVuVifInputs *vif) {
  /* Reject unsupported controls before any availability or architectural
   * effect. A supported source dependency advances the shared availability
   * state. */
  uint32_t accepted = vu_validate_pair(s, u, l, end, unit, vif);
  if (accepted)
    return accepted;
  vu_advance(s, vu_pair_wait(s, u, l));
  uint32_t upper_values[4] = {0, 0, 0, 0};
  uint32_t lower_values[4] = {0, 0, 0, 0};
  uint32_t mac = 0, sticky = 0, integer = 0;
  uint32_t op = l->opcode, base = 0, control = vu_control(op), target = 0;
  uint32_t address_value = 0;
  uint32_t q_result = 0, q_flags = 0;
  uint32_t clip = 0;
  uint32_t random = s->scalar_r;
  uint32_t was_branch = s->branch_pending;
  uint32_t discard_lower = vu_discard_lower(u, l);
  if (control) {
    /* Capture JR/JALR input before writing the link VI, including source/link
     * overlap. Branch link values are pair indices; micro_pc is in bytes. */
    target = vu_control_target(s, l, 0);
    integer = (s->micro_pc + 16) / 8;
  }
  /* Capture all operands before writes, including rotation with identical VF.
   */
  if (u->opcode == REEMOTION_VU_CLIP)
    clip = vu_clip_result(s, u->source, u->target);
#ifdef REEMOTION_VU_NATIVE_SIMD
  else if (vu_simd_arithmetic(u->opcode)) {
    uint32_t a[4] = {0}, b[4] = {0}, acc[4] = {0};
    for (uint32_t c = 0; c < 4; ++c)
      if (u->mask & (8u >> c)) {
        a[c] = vu_vf(s, u->source, vu_outer(u->opcode) ? (c + 1) % 3 : c);
        b[c] = u->component == REEMOTION_VU_COMPONENT_I ? s->scalar_i
               : u->component == REEMOTION_VU_COMPONENT_Q
                   ? s->scalar_q
                   : vu_vf(s, u->target,
                           vu_outer(u->opcode) ? (c + 2) % 3
                           : u->component < 4  ? u->component
                                               : c);
        acc[c] = s->acc[c];
      }
    const uint32_t arithmetic =
        u->opcode == REEMOTION_VU_OPMULA   ? REEMOTION_VU_MULA
        : u->opcode == REEMOTION_VU_OPMSUB ? REEMOTION_VU_MSUB
                                           : u->opcode;
    vu_numeric4(upper_values, &mac, &sticky, arithmetic, a, b, acc, u->mask);
  }
#endif
  else if (u->opcode) {
    for (uint32_t c = 0; c < 4; ++c)
      if (u->mask & (8u >> c)) {
        uint32_t lhs =
            vu_vf(s, u->source, vu_outer(u->opcode) ? (c + 1) % 3 : c);
        if (vu_unary(u->opcode)) {
          upper_values[c] = vu_convert(u->opcode, lhs, (uint32_t)u->immediate);
          continue;
        }
        struct ReEmotionVuNumericV1 n;
        uint32_t rhs = u->component == REEMOTION_VU_COMPONENT_I ? s->scalar_i
                       : u->component == REEMOTION_VU_COMPONENT_Q
                           ? s->scalar_q
                           : vu_vf(s, u->target,
                                   vu_outer(u->opcode) ? (c + 2) % 3
                                   : u->component < 4  ? u->component
                                                       : c);
        if (u->opcode == REEMOTION_VU_MAX || u->opcode == REEMOTION_VU_MINI) {
          upper_values[c] = vu_select(u->opcode, lhs, rhs);
          continue;
        }
        uint32_t arithmetic =
            u->opcode == REEMOTION_VU_OPMULA   ? REEMOTION_VU_MULA
            : u->opcode == REEMOTION_VU_OPMSUB ? REEMOTION_VU_MSUB
                                               : u->opcode;
        vu_numeric(&n, arithmetic, lhs, rhs, s->acc[c], &sticky);
        upper_values[c] = n.bits;
        for (uint32_t flag = 0; flag < 4; ++flag)
          mac |= ((n.flags >> flag) & 1u) << (flag * 4 + 3 - c);
      }
  }
  if (op && op != REEMOTION_VU_LOI && !control) {
    if (op == REEMOTION_VU_XTOP || op == REEMOTION_VU_XITOP) {
      integer = (op == REEMOTION_VU_XTOP ? vif->top : vif->itop) &
                (unit ? 1023u : 255u);
    } else if (op == REEMOTION_VU_RINIT || op == REEMOTION_VU_RXOR) {
      uint32_t mantissa = vu_vf(s, l->source, l->component) & 0x7fffffu;
      random = op == REEMOTION_VU_RINIT ? mantissa : random ^ mantissa;
    } else if (op == REEMOTION_VU_RGET || op == REEMOTION_VU_RNEXT) {
      /* Polynomial x^23+x^5+1. RNEXT advances even when no VF lane can
       * receive its result; this is deterministic guest state, not host RNG. */
      if (op == REEMOTION_VU_RNEXT)
        random =
            ((random << 1) ^ ((random >> 4) & 1u) ^ ((random >> 22) & 1u)) &
            0x7fffffu;
      for (uint32_t c = 0; c < 4; ++c)
        lower_values[c] = 0x3f800000u | random;
    } else if (vu_fdiv(op)) {
      vu_fdiv_result(&q_result, &q_flags, op, vu_vf(s, l->source, l->component),
                     vu_vf(s, l->target, (uint32_t)l->immediate));
    } else if (vu_flag_read(op)) {
      // Readers observe the pre-tick published image. No flag-read stall or
      // this pair's simultaneous upper flag result may make it visible early.
      integer = vu_flag_result(s, l);
    } else if (op == REEMOTION_VU_FCSET || op == REEMOTION_VU_FSSET) {
      // Setter effects are queued below, after both halves capture sources.
    } else if (op == REEMOTION_VU_WAITQ) {
      // The pre-issue resource wait already published Q; no separate write.
    } else if (vu_load(op) || vu_store(op) || vu_integer_load(op) ||
               vu_integer_store(op)) {
      /* VU0/VU1 DataMem have 256/1024 quadwords. Address wrap belongs to this
       * qword bank and does not permit MicroMem execution wrap or EE address
       * mirroring. Masked lanes remain independent even when source and
       * destination overlap. */
      uint32_t address = vu_vi(s, l->source);
      if (vu_update_address(op)) {
        const uint32_t decrement =
            op == REEMOTION_VU_LQD || op == REEMOTION_VU_SQD;
        // VI00 never changes, even for pre-decrement addressing. Compute all
        // updates from old operands and commit them separately from VF writes.
        address_value =
            l->source ? (address + (decrement ? 0xffffu : 1u)) & 0xffffu : 0;
        if (decrement)
          address = address_value;
      }
      base = ((address + (uint32_t)l->immediate) & (unit ? 1023u : 255u)) * 16;
      for (uint32_t c = 0; c < 4; ++c)
        if (l->mask & (8u >> c)) {
          if (vu_integer_store(op))
            lower_values[c] = vu_vi(s, l->destination);
          else if (vu_store(op))
            lower_values[c] = vu_vf(s, l->destination, c);
          else {
            for (uint32_t b = 0; b < 4; ++b)
              lower_values[c] |= (uint32_t)data[base + c * 4 + b] << (b * 8);
            if (vu_integer_load(op))
              integer = lower_values[c] & 0xffffu;
          }
        }
    } else if (op == REEMOTION_VU_MOVE || op == REEMOTION_VU_MR32) {
      for (uint32_t c = 0; c < 4; ++c)
        lower_values[c] =
            vu_vf(s, l->source, op == REEMOTION_VU_MR32 ? (c + 1) & 3 : c);
    } else if (op == REEMOTION_VU_MFIR) {
      /* MFIR broadcasts a sign-extended VI raw value, not a float conversion.
       * MTIR takes the chosen VF raw low16 at writeback for the same reason. */
      integer = vu_vi(s, l->source);
      integer |= (integer & 0x8000u) ? 0xffff0000u : 0;
      for (uint32_t c = 0; c < 4; ++c)
        lower_values[c] = integer;
    } else if (op == REEMOTION_VU_MTIR)
      integer = vu_vf(s, l->source, l->component);
    else {
      uint32_t a = vu_vi(s, l->source), b = vu_vi(s, l->target);
      if (op == REEMOTION_VU_ISUBIU)
        integer = a - (uint32_t)l->immediate;
      else if (op == REEMOTION_VU_IADD)
        integer = a + b;
      else if (op == REEMOTION_VU_ISUB)
        integer = a - b;
      else if (op == REEMOTION_VU_IAND)
        integer = a & b;
      else if (op == REEMOTION_VU_IOR)
        integer = a | b;
      else
        integer = a + (uint32_t)l->immediate;
    }
  }
  vu_tick(s);
  /* Effects start here, after operand capture and complete validation. There
   * are no fallible operations below this boundary: one accepted pair commits
   * its masked writes, flags, readiness and PC as a unit. */
  if (u->opcode && u->opcode != REEMOTION_VU_CLIP) {
    for (uint32_t c = 0; c < 4; ++c)
      if (u->mask & (8u >> c)) {
        if (vu_acc_write(u->opcode)) {
          s->acc[c] = upper_values[c];
          s->acc_ready[c] = 3;
        } else if (u->destination) {
          s->vf[u->destination][c] = upper_values[c];
          s->vf_ready[u->destination][c] = 3;
        }
      }
  }
  uint32_t flag_kind = 0, flag_status = 0;
  if (vu_upper_flags(u->opcode)) {
    /* MAC packs x..w in each Z/S/U/O nibble. Current status reduces those
     * lane flags; sticky status also retains intermediate multiply flags.
     * COP1 cause-mask logic is deliberately not reused for these VU fields. */
    for (uint32_t flag = 0; flag < 4; ++flag)
      if (mac & (15u << (flag * 4)))
        flag_status |= 1u << flag;
    flag_status |= sticky << 6;
    flag_kind |= 1;
  }
  if (op == REEMOTION_VU_FSSET) {
    flag_status = (flag_status & 15u) | ((uint32_t)l->immediate & 0xfc0u);
    flag_kind |= 2;
  }
  if (u->opcode == REEMOTION_VU_CLIP || op == REEMOTION_VU_FCSET) {
    if (op == REEMOTION_VU_FCSET)
      clip = (uint32_t)l->immediate;
    s->clip_working = clip;
    flag_kind |= 4;
  }
  vu_queue_flags(s, mac, flag_status, clip, flag_kind);
  // Upper destination priority suppresses only VF writeback, never R's
  // independent update. RINIT/RXOR already captured pre-pair VF source bits.
  if (op == REEMOTION_VU_RINIT || op == REEMOTION_VU_RXOR ||
      op == REEMOTION_VU_RNEXT)
    s->scalar_r = random;
  /* Both halves consumed the pre-pair register image above. In particular,
   * SQ/MTIR cannot observe this pair's upper result, and arithmetic cannot
   * observe this pair's lower load/move. Commit both accepted halves once. */
  if (op && !discard_lower) {
    if (vu_fdiv(op)) {
      // One issue step has elapsed at this commit boundary. Six/twelve more
      // steps produce the documented seven/thirteen-step Q visibility.
      s->q_pending = q_result;
      s->q_flags = q_flags;
      s->q_ready = op == REEMOTION_VU_RSQRT ? 12 : 6;
    } else if (op == REEMOTION_VU_WAITQ || op == REEMOTION_VU_FCSET ||
               op == REEMOTION_VU_FSSET || op == REEMOTION_VU_RINIT ||
               op == REEMOTION_VU_RXOR) {
      // No register write: an idle WAITQ must preserve even raw published Q.
    } else if (op == REEMOTION_VU_LOI) {
      /* Upper consumed the preceding I. Store all raw32 bits only now; this
       * lower word has no VI, memory or branch effect and incurs no I wait. */
      s->scalar_i = (uint32_t)l->immediate;
    } else if (control) {
      if (l->destination) {
        /* BAL/JALR link values use the immediate branch-value bypass. */
        s->vi[l->destination] = (uint16_t)integer;
        s->vi_ready[l->destination] = 0;
        s->vi_branch_ready[l->destination] = 0;
      }
      s->branch_pending = 1;
      s->branch_target = target;
      s->branch_pc = s->micro_pc;
    } else if (vu_store(op) || vu_integer_store(op)) {
      for (uint32_t c = 0; c < 4; ++c)
        if (l->mask & (8u >> c))
          for (uint32_t b = 0; b < 4; ++b)
            data[base + c * 4 + b] = (uint8_t)(lower_values[c] >> (b * 8));
    } else if (op == REEMOTION_VU_MTIR || vu_integer(op) ||
               vu_integer_load(op) || vu_flag_read(op) ||
               op == REEMOTION_VU_XTOP || op == REEMOTION_VU_XITOP) {
      if (l->destination) {
        s->vi[l->destination] = (uint16_t)integer;
        s->vi_ready[l->destination] = vu_integer_load(op) ? 3 : 0;
        // Flag checks have the documented immediate conditional-branch
        // bypass; they must not inherit ordinary arithmetic's old-value rule.
        s->vi_branch_ready[l->destination] =
            (vu_integer_load(op) || vu_flag_read(op)) ? 0 : 1;
      }
    } else if (l->destination)
      for (uint32_t c = 0; c < 4; ++c)
        if (l->mask & (8u >> c)) {
          s->vf[l->destination][c] = lower_values[c];
          s->vf_ready[l->destination][c] = 3;
        }
  }
  if (vu_update_address(op) && l->source) {
    // Whole-VF upper priority discards only the lower VF result. The load's
    // VI increment/decrement still commits, including an empty component mask.
    s->vi[l->source] = (uint16_t)address_value;
    s->vi_ready[l->source] = 0;
    s->vi_branch_ready[l->source] = 1;
  }
  s->vi[0] = 0;
  /* Normalize constant-register storage at the commit boundary as well as
   * synthesizing constant reads. Shared state inspected by a caller therefore
   * agrees with architectural VF00/VI00 even after attempted writes. */
  for (uint32_t c = 0; c < 4; ++c) {
    s->vf[0][c] = c == 3 ? 0x3f800000u : 0;
    s->vf_ready[0][c] = 0;
  }
  s->vi_ready[0] = 0;
  s->vi_branch_ready[0] = 0;
  s->micro_pc += 8;
  if (was_branch) {
    /* This pair was the slot. Use the saved destination, not its current VI. */
    s->micro_pc = s->branch_target;
    s->branch_pending = 0;
    s->branch_target = 0;
    s->branch_pc = 0;
  }
  if (s->end_pending) {
    /* This accepted pair is the E delay slot. Publish drained
     * functional readiness on completion so a later explicit start inherits
     * the data/register results without an artificial unfinished dependency. */
    uint32_t flag_wait =
        s->flag_count ? s->flag_pending[s->flag_count - 1][4] : 0;
    vu_advance(s, vu_max_wait(s->q_ready, flag_wait));
    s->end_pending = 2;
    s->vi_history_count = s->vi_history_cursor = 0;
    for (uint32_t row = 0; row < 4; ++row)
      for (uint32_t r = 0; r < 16; ++r)
        s->vi_history[row][r] = 0;
    /* Completion observes drained functional state. */
    for (uint32_t r = 0; r < 32; ++r)
      for (uint32_t c = 0; c < 4; ++c)
        s->vf_ready[r][c] = 0;
    for (uint32_t c = 0; c < 4; ++c)
      s->acc_ready[c] = 0;
    for (uint32_t r = 0; r < 16; ++r) {
      s->vi_ready[r] = 0;
      s->vi_branch_ready[r] = 0;
    }
  } else if (end)
    s->end_pending = 1;
  return 0;
}
VU_INLINE uint32_t vu_apply_pair(uint8_t *data, struct ReEmotionVuStateV7 *s,
                                 const struct ReEmotionVuOperationV1 *u,
                                 const struct ReEmotionVuOperationV1 *l,
                                 uint32_t end) {
  return vu_apply_pair_unit(data, s, u, l, end, 0, 0);
}
#endif
