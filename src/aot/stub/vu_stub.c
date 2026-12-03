#define REEMOTION_VU_NATIVE_SIMD
#include "vu_semantics.h"
/* Offline blocks specialize these definitions with constant decoded inputs.
 * The interpreter includes the same core directly, keeping validation and
 * commit order shared without a product Runtime call for every VU pair. */
uint32_t reemotion_vu_pair_v7(uint8_t *data, struct ReEmotionVuStateV7 *state,
                              const struct ReEmotionVuOperationV1 *upper,
                              const struct ReEmotionVuOperationV1 *lower,
                              uint32_t end) {
  return vu_apply_pair(data, state, upper, lower, end);
}

uint32_t reemotion_vu_state_valid_v7(const struct ReEmotionVuStateV7 *state) {
  /* Validation is pure and may precede native entry checks. A true result
   * does not prove that the next opcode/dependency is supported. */
  return (uint32_t)vu_state_valid(state);
}

/* The portable seed binds these two scalar adapters after target selection. */
uint64_t reemotion_stub_fp_save_v1(void);
void reemotion_stub_fp_restore_v1(uint64_t);

static inline uint32_t vu_block_begin_unit(
    const uint8_t *micro, const struct ReEmotionVuStateV7 *state,
    struct ReEmotionVuReplyV1 *reply, const uint8_t *expected, uint32_t pc,
    uint32_t length, uint64_t *saved, uint32_t aarch64, uint32_t unit) {
  reply->retired = 0;
  reply->stop_pc = state->micro_pc;
  reply->reserved = 0;
  /* Full-byte matching protects direct native calls as well as directory
   * lookup. Mismatch precedes state effects and host FP environment access. */
  for (uint32_t at = 0; at < length; ++at)
    if (micro[pc + at] != expected[at])
      return 1;
  *saved = reemotion_stub_fp_save_v1();
  const uint64_t mask = aarch64 ? UINT64_C(0x07c89f03) : UINT64_C(0xffc0);
  const uint64_t controls = aarch64 ? 0 : UINT64_C(0x1f80);
  if (!vu_state_valid_unit(state, unit) || state->micro_pc != pc ||
      state->end_pending || state->branch_pending ||
      (*saved & mask) != controls) {
    reemotion_stub_fp_restore_v1(*saved);
    return 2;
  }
  return 0;
}

/* Distinct native entry contracts keep VIF observation and memory-domain
 * checks explicit without changing the existing VU0 calling convention. */
extern inline uint32_t reemotion_vu_block_begin_v7(
    const uint8_t *micro, const struct ReEmotionVuStateV7 *state,
    struct ReEmotionVuReplyV1 *reply, const uint8_t *expected, uint32_t pc,
    uint32_t length, uint64_t *saved, uint32_t aarch64) {
  return vu_block_begin_unit(micro, state, reply, expected, pc, length, saved,
                             aarch64, 0);
}
extern inline uint32_t reemotion_vu1_block_begin_v7(
    const uint8_t *micro, const struct ReEmotionVuStateV7 *state,
    struct ReEmotionVuReplyV1 *reply, const uint8_t *expected, uint32_t pc,
    uint32_t length, uint64_t *saved, uint32_t aarch64) {
  return vu_block_begin_unit(micro, state, reply, expected, pc, length, saved,
                             aarch64, 1);
}
uint32_t reemotion_vu1_pair_v7(uint8_t *data, struct ReEmotionVuStateV7 *state,
                               const struct ReEmotionVuOperationV1 *upper,
                               const struct ReEmotionVuOperationV1 *lower,
                               uint32_t end,
                               const struct ReEmotionVuVifInputs *vif) {
  return vu_apply_pair_unit(data, state, upper, lower, end, 1, vif);
}

extern inline uint32_t
reemotion_vu_block_finish_v7(const struct ReEmotionVuStateV7 *state,
                             struct ReEmotionVuReplyV1 *reply, uint64_t retired,
                             uint32_t reason, uint64_t saved) {
  /* Retired excludes a rejected pair; restoring FP controls also restores
   * caller exception status on all exits after a successful begin. */
  reply->retired = retired;
  reply->stop_pc = state->micro_pc;
  reply->reserved = 0;
  reemotion_stub_fp_restore_v1(saved);
  return reason;
}

extern inline uint32_t reemotion_vu_budget_unlimited_v1(uint64_t limit) {
  return limit == 0;
}

extern inline uint32_t reemotion_vu_budget_v1(uint64_t limit,
                                              uint64_t retired) {
  return !limit || retired < limit ? 0 : 4;
}
