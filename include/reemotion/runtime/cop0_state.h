#ifndef REEMOTION_COP0_STATE_H
#define REEMOTION_COP0_STATE_H
#include "reemotion/runtime/abi_constants.h"
#include <stddef.h>
#include <stdint.h>

/* Functional HLE register profile, not a BIOS reset image. The execution
 * owner retains this bank through native/interpretive handoffs. Indexed TLB
 * writes commit only package-approved stages; timers, cache residency and
 * interrupt delivery are not synthesized. */
struct __attribute__((aligned(REEMOTION_COP0_ALIGNMENT))) ReEmotionCop0StateV1 {
  uint32_t layout_id;
  uint32_t status;
  uint32_t wired;
  uint32_t random;
  uint32_t tag_lo;
  uint32_t reserved[3];
  uint32_t index, page_mask, entry_hi, entry_lo0, entry_lo1;
  uint32_t reserved2[3];
  uint32_t tlb[48][4];
};
#define REEMOTION_COP0_STATUS_MASK UINT32_C(0xf0c79c1f)
#define REEMOTION_COP0_EIE UINT32_C(0x10000)
/* Direct HLE startup: kernel mode, usable COP0 and user EI/DI; CPU interrupt
 * masks admit INTC/DMAC, while EIE remains guest-controlled. Not a ROM reset.
 */
#define REEMOTION_COP0_HLE_INITIAL_STATUS UINT32_C(0x10020c01)
#ifdef __cplusplus
static_assert(sizeof(ReEmotionCop0StateV1) == REEMOTION_COP0_BYTES);
static_assert(offsetof(ReEmotionCop0StateV1, index) == 32);
static_assert(offsetof(ReEmotionCop0StateV1, tlb) == 64);
static_assert(offsetof(ReEmotionCop0StateV1, status) == 4);
static_assert(offsetof(ReEmotionCop0StateV1, wired) == 8);
static_assert(offsetof(ReEmotionCop0StateV1, random) == 12);
static_assert(offsetof(ReEmotionCop0StateV1, tag_lo) == 16);
static_assert(offsetof(ReEmotionCop0StateV1, reserved) == 20);
#else
_Static_assert(sizeof(struct ReEmotionCop0StateV1) == REEMOTION_COP0_BYTES,
               "COP0 bank size");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, index) == 32,
               "Index offset");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, tlb) == 64, "TLB offset");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, status) == 4,
               "Status offset");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, wired) == 8,
               "Wired offset");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, random) == 12,
               "Random offset");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, tag_lo) == 16,
               "TagLo offset");
_Static_assert(offsetof(struct ReEmotionCop0StateV1, reserved) == 20,
               "Reserved offset");
#endif
#ifdef __cplusplus
#define REEMOTION_COP0_ASSERT static_assert
#define REEMOTION_COP0_ALIGNOF alignof
#else
#define REEMOTION_COP0_ASSERT _Static_assert
#define REEMOTION_COP0_ALIGNOF _Alignof
#endif
REEMOTION_COP0_ASSERT(REEMOTION_COP0_ALIGNOF(struct ReEmotionCop0StateV1) ==
                          REEMOTION_COP0_ALIGNMENT,
                      "COP0 alignment");
REEMOTION_COP0_ASSERT(offsetof(struct ReEmotionCop0StateV1, page_mask) == 36,
                      "PageMask offset");
REEMOTION_COP0_ASSERT(offsetof(struct ReEmotionCop0StateV1, entry_hi) == 40,
                      "EntryHi offset");
REEMOTION_COP0_ASSERT(offsetof(struct ReEmotionCop0StateV1, entry_lo0) == 44,
                      "EntryLo0 offset");
REEMOTION_COP0_ASSERT(offsetof(struct ReEmotionCop0StateV1, entry_lo1) == 48,
                      "EntryLo1 offset");
REEMOTION_COP0_ASSERT(offsetof(struct ReEmotionCop0StateV1, reserved2) == 52,
                      "COP0 reserved tail offset");
#undef REEMOTION_COP0_ASSERT
#undef REEMOTION_COP0_ALIGNOF
#endif
