#ifndef REEMOTION_EE_CONTEXT_ABI_H
#define REEMOTION_EE_CONTEXT_ABI_H
#include "reemotion/runtime/abi_constants.h"
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
#define REEMOTION_STUB_ASSERT static_assert
#define REEMOTION_STUB_ALIGNOF alignof
#else
#define REEMOTION_STUB_ASSERT _Static_assert
#define REEMOTION_STUB_ALIGNOF _Alignof
#endif
typedef unsigned __int128 ReEmotionB128;
/* Orthogonal bank materialization and explicitly bound COP1 access. */
#define REEMOTION_EE_FPR_MATERIALIZED (UINT64_C(1) << 2)
#define REEMOTION_EE_COP1_ACCESS_BOUND (UINT64_C(1) << 8)
#define REEMOTION_EE_COP1_ACCESS_ENABLED (UINT64_C(1) << 9)
#define REEMOTION_EE_COP2_ACCESS_BOUND (UINT64_C(1) << 10)
#define REEMOTION_EE_COP2_ACCESS_ENABLED (UINT64_C(1) << 11)

struct __attribute__((aligned(REEMOTION_EE_CONTEXT_ALIGNMENT)))
ReEmotionEeContextV1 {
  /* The header describes a recoverable instruction boundary, not the host
   * register allocator. captured_target keeps full B64 through delayed JR. */
  uint32_t layout_id;
  uint32_t struct_bytes;
  uint32_t pc;
  uint32_t control_flags;
  uint32_t branch_pc;
  uint32_t after_delay_pc;
  uint64_t captured_target;
  /* Identity/generations let explicit HLE handoffs detect a replaced context
   * or changed control flow before continuing a captured native path. */
  uint64_t context_id;
  uint64_t lifecycle_generation;
  uint64_t control_generation;
  uint64_t service_sequence;
  /* Raw B128 storage is shared by native and IR execution. Scalar writes
   * preserve high64; instruction-specific word extension occurs in low64. */
  ReEmotionB128 gpr[32];
  uint64_t lo0;
  uint64_t hi0;
  uint64_t lo1;
  uint64_t hi1;
  uint32_t sa;
  uint32_t reserved0;
  /* Cost publication and pending tokens are handoff fields. Their presence
   * does not imply implemented cycle scheduling or pending-operation resume. */
  uint64_t published_cost;
  uint64_t pending_operation;
  uint64_t state_features;
  uint32_t fpr[32];
  uint32_t fpu_acc;
  uint32_t fcsr;
  uint64_t unit_state_generation;
  /* Reserved fields stay zero; these assertions preserve the published ABI
   * independently of a compiler's internal representation or future features.
   */
  uint8_t reserved1[48];
};

REEMOTION_STUB_ASSERT(sizeof(uint8_t) == 1, "B8 size");
REEMOTION_STUB_ASSERT(sizeof(uint32_t) == 4, "B32 size");
REEMOTION_STUB_ASSERT(sizeof(uint64_t) == 8, "B64 size");
REEMOTION_STUB_ASSERT(sizeof(ReEmotionB128) == 16, "B128 size");
REEMOTION_STUB_ASSERT(REEMOTION_STUB_ALIGNOF(ReEmotionB128) == 16,
                      "GPR alignment");
REEMOTION_STUB_ASSERT(sizeof(struct ReEmotionEeContextV1) ==
                          REEMOTION_EE_CONTEXT_BYTES,
                      "EE context size");
REEMOTION_STUB_ASSERT(REEMOTION_STUB_ALIGNOF(struct ReEmotionEeContextV1) ==
                          REEMOTION_EE_CONTEXT_ALIGNMENT,
                      "EE context alignment");

#define CHECK_OFFSET(field, offset)                                            \
  REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionEeContextV1, field) ==        \
                            offset,                                            \
                        "EE offset: " #field)
CHECK_OFFSET(layout_id, 0x000);
CHECK_OFFSET(struct_bytes, 0x004);
CHECK_OFFSET(pc, 0x008);
CHECK_OFFSET(control_flags, 0x00c);
CHECK_OFFSET(branch_pc, 0x010);
CHECK_OFFSET(after_delay_pc, 0x014);
CHECK_OFFSET(captured_target, 0x018);
CHECK_OFFSET(context_id, 0x020);
CHECK_OFFSET(lifecycle_generation, 0x028);
CHECK_OFFSET(control_generation, 0x030);
CHECK_OFFSET(service_sequence, 0x038);
CHECK_OFFSET(gpr, 0x040);
CHECK_OFFSET(lo0, 0x240);
CHECK_OFFSET(hi0, 0x248);
CHECK_OFFSET(lo1, 0x250);
CHECK_OFFSET(hi1, 0x258);
CHECK_OFFSET(sa, 0x260);
CHECK_OFFSET(reserved0, 0x264);
CHECK_OFFSET(published_cost, 0x268);
CHECK_OFFSET(pending_operation, 0x270);
CHECK_OFFSET(state_features, 0x278);
CHECK_OFFSET(fpr, 0x280);
CHECK_OFFSET(fpu_acc, 0x300);
CHECK_OFFSET(fcsr, 0x304);
CHECK_OFFSET(unit_state_generation, 0x308);
CHECK_OFFSET(reserved1, 0x310);
#undef CHECK_OFFSET

#undef REEMOTION_STUB_ASSERT
#undef REEMOTION_STUB_ALIGNOF
#endif
