#ifndef REEMOTION_MAPPING_ABI_H
#define REEMOTION_MAPPING_ABI_H
#include "reemotion/runtime/abi_constants.h"
#include <stddef.h>
#include <stdint.h>
/* Pointer-free records are also LLVM constants. flags uses ELF R/W/X bits;
 * cache is descriptive in the coherent functional profile. owner is a TLB
 * index, or UINT32_MAX for the default HLE address view. */
struct ReEmotionMappingRangeV1 {
  uint32_t address, length, offset, bank, flags, cache, owner;
};
struct ReEmotionMappingStepV1 {
  uint32_t pc, opcode, index, mask, hi, lo0, lo1, next_stage;
};
struct ReEmotionMappingStageV1 {
  const struct ReEmotionMappingRangeV1 *ranges;
  uint32_t count, reserved;
};
/* Runtime-owned, per-instance cursor; tables borrow the accepted package.
 * This record carries no CPU state and providers must not change it. */
struct ReEmotionMappingStateV1 {
  const struct ReEmotionMappingStageV1 *stages;
  const struct ReEmotionMappingStepV1 *steps;
  uint32_t stage_count, step_count, stage, reserved;
  uint64_t identity;
};
#ifdef __cplusplus
#define REEMOTION_MAP_ASSERT static_assert
#else
#define REEMOTION_MAP_ASSERT _Static_assert
#endif
REEMOTION_MAP_ASSERT(sizeof(struct ReEmotionMappingRangeV1) ==
                         REEMOTION_MAPPING_RANGE_BYTES,
                     "Mapping range size");
REEMOTION_MAP_ASSERT(sizeof(struct ReEmotionMappingStepV1) ==
                         REEMOTION_MAPPING_STEP_BYTES,
                     "Mapping step size");
REEMOTION_MAP_ASSERT(sizeof(struct ReEmotionMappingStageV1) ==
                         REEMOTION_MAPPING_STAGE_BYTES,
                     "Mapping stage size");
REEMOTION_MAP_ASSERT(sizeof(struct ReEmotionMappingStateV1) ==
                         REEMOTION_MAPPING_STATE_BYTES,
                     "Mapping state size");
#define REEMOTION_MAP_OFFSET(type, field, offset)                              \
  REEMOTION_MAP_ASSERT(offsetof(struct type, field) == offset,                 \
                       "Mapping offset: " #field)
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, address, 0);
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, length, 4);
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, offset, 8);
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, bank, 12);
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, flags, 16);
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, cache, 20);
REEMOTION_MAP_OFFSET(ReEmotionMappingRangeV1, owner, 24);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, pc, 0);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, opcode, 4);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, index, 8);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, mask, 12);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, hi, 16);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, lo0, 20);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, lo1, 24);
REEMOTION_MAP_OFFSET(ReEmotionMappingStepV1, next_stage, 28);
REEMOTION_MAP_OFFSET(ReEmotionMappingStageV1, ranges, 0);
REEMOTION_MAP_OFFSET(ReEmotionMappingStageV1, count, 8);
REEMOTION_MAP_OFFSET(ReEmotionMappingStageV1, reserved, 12);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, stages, 0);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, steps, 8);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, stage_count, 16);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, step_count, 20);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, stage, 24);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, reserved, 28);
REEMOTION_MAP_OFFSET(ReEmotionMappingStateV1, identity, 32);
#undef REEMOTION_MAP_OFFSET
#undef REEMOTION_MAP_ASSERT
#endif
