#ifndef REEMOTION_MEMORY_ABI_H
#define REEMOTION_MEMORY_ABI_H
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/runtime/mapping_abi.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Static-mapping memory-view layout3. Backings and mapping adapters borrow
 * execution-owner storage; providers cannot change the cursor or access CPU
 * context through this view. */
struct ReEmotionProtectedRangeV0 {
  uint32_t bank, begin, end;
};
struct ReEmotionMemoryViewV1 {
  uint8_t *ram;
  uint8_t *scratchpad;
  const struct ReEmotionProtectedRangeV0 *protected_ranges;
  uint32_t protected_count;
  uint32_t reserved;
  uint8_t *vu0_micro;
  uint8_t *vu0_data;
  struct ReEmotionMappingStateV1 *mapping;
  uint64_t reserved2;
};
#ifdef __cplusplus
static_assert(sizeof(ReEmotionMemoryViewV1) == REEMOTION_MEMORY_VIEW_BYTES);
static_assert(sizeof(ReEmotionProtectedRangeV0) ==
              REEMOTION_PROTECTED_RANGE_BYTES);
#else
_Static_assert(sizeof(struct ReEmotionMemoryViewV1) ==
                   REEMOTION_MEMORY_VIEW_BYTES,
               "memory view size");
_Static_assert(sizeof(struct ReEmotionProtectedRangeV0) ==
                   REEMOTION_PROTECTED_RANGE_BYTES,
               "protected range size");
#endif
enum {
  REEMOTION_STUB_RAM_BYTES = 0x02000000,
  REEMOTION_STUB_SPR_BYTES = 0x4000
};
enum {
  REEMOTION_STUB_RAM = 1,
  REEMOTION_STUB_SPR = 2,
  REEMOTION_STUB_VU_MICRO = 4,
  REEMOTION_STUB_VU_DATA = 5
};
/* status 0 completes once; 1..4 leave the access unperformed. No callbacks,
 * scheduling, CPU-state access or retained output pointers are permitted. */
uint32_t reemotion_mmio_read_v1(struct ReEmotionMemoryViewV1 *, uint64_t,
                                uint32_t, unsigned __int128 *);
/* Explicit low/high halves avoid target-specific aggregate ABI coercion.
 * This retains signature6's existing x86_64 machine-level argument order. */
uint32_t reemotion_mmio_write_v1(struct ReEmotionMemoryViewV1 *, uint64_t,
                                 uint32_t, uint64_t bits_lo, uint64_t bits_hi);
#ifdef __cplusplus
}
#endif
#endif
