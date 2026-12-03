#ifndef REEMOTION_EE_CODE_PAGES_H
#define REEMOTION_EE_CODE_PAGES_H

#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"

/* Optional owner-private proof, advertised by code->reserved. The ordinary
 * dirty word is first, so older packages retain their complete manual checks.
 * Missing capability in an older Runtime also retains those checks. Neither
 * the Machine nor code-state layout, guest context or imports change.
 */
#define REEMOTION_EE_CODE_PAGES_V1 UINT32_C(0x50414731)
struct ReEmotionEeCodePagesV1 {
  volatile int32_t dirty;
  uint32_t page_shift;
  const volatile int32_t *pages[2];
  uint32_t page_count[2];
  const struct ReEmotionMemoryViewV1 *memory;
  const struct ReEmotionMappingStateV1 *mapping;
  uint64_t mapping_identity;
  const uint8_t *backing[2];
};

#ifdef __cplusplus
static_assert(offsetof(ReEmotionEeCodePagesV1, dirty) == 0);
#else
_Static_assert(offsetof(struct ReEmotionEeCodePagesV1, dirty) == 0,
               "EE page proof begins with the ordinary dirty word");
#endif

#endif
