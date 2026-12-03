#ifndef REEMOTION_EE_CONTEXT_STUB_H
#define REEMOTION_EE_CONTEXT_STUB_H

#ifdef __cplusplus
#define REEMOTION_STUB_ASSERT static_assert
#define REEMOTION_STUB_ALIGNOF alignof
extern "C" {
#else
#define REEMOTION_STUB_ASSERT _Static_assert
#define REEMOTION_STUB_ALIGNOF _Alignof
#endif

#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/vu0_abi.h"
#include <stddef.h>
#include <stdint.h>

#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/hle_abi.h"
#ifdef __cplusplus
#define REEMOTION_STUB_ASSERT static_assert
#else
#define REEMOTION_STUB_ASSERT _Static_assert
#endif

/* Private lowering memory view, not the product Runtime/package ABI.
 * Backings must be disjoint from context, this record and protected_ranges.
 * RAM aliases use the SAME ram pointer; do not supply independent host aliases.
 * Providers install validated backing-offset ranges before native execution.
 */
REEMOTION_STUB_ASSERT(sizeof(void *) == 8, "stub host pointer size");
REEMOTION_STUB_ASSERT(sizeof(struct ReEmotionMemoryViewV1) ==
                          REEMOTION_MEMORY_VIEW_BYTES,
                      "memory view size");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, ram) == 0,
                      "RAM pointer offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, scratchpad) == 8,
                      "SPR pointer offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1,
                               protected_ranges) == 16,
                      "protection pointer offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, protected_count) ==
                          24,
                      "protection count offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, reserved) == 28,
                      "reserved offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, vu0_micro) == 32,
                      "MicroMem offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, vu0_data) == 40,
                      "DataMem offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, mapping) == 48,
                      "mapping offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionMemoryViewV1, reserved2) == 56,
                      "reserved2 offset");
REEMOTION_STUB_ASSERT(sizeof(struct ReEmotionMappingRangeV1) ==
                          REEMOTION_MAPPING_RANGE_BYTES,
                      "mapping record size");
REEMOTION_STUB_ASSERT(sizeof(struct ReEmotionMappingStepV1) ==
                          REEMOTION_MAPPING_STEP_BYTES,
                      "mapping step size");
uint32_t reemotion_stub_mapping_guard_v1(struct ReEmotionMemoryViewV1 *,
                                         uint64_t, uint32_t);
REEMOTION_STUB_ASSERT(sizeof(struct ReEmotionProtectedRangeV0) ==
                          REEMOTION_PROTECTED_RANGE_BYTES,
                      "protected range size");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionProtectedRangeV0, bank) == 0,
                      "protected bank offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionProtectedRangeV0, begin) == 4,
                      "protected begin offset");
REEMOTION_STUB_ASSERT(offsetof(struct ReEmotionProtectedRangeV0, end) == 8,
                      "protected end offset");

void clone_context(struct ReEmotionEeContextV1 *destination,
                   const struct ReEmotionEeContextV1 *source);
void sync_context(struct ReEmotionEeContextV1 *destination,
                  const struct ReEmotionEeContextV1 *source);
/* Memory access never observes or modifies CPU context, including MMIO. */
uint32_t reemotion_stub_read_v0(struct ReEmotionMemoryViewV1 *,
                                uint64_t address, uint32_t width,
                                ReEmotionB128 *out_bits);
uint32_t reemotion_stub_write_v0(struct ReEmotionMemoryViewV1 *,
                                 uint64_t address, uint32_t width,
                                 uint64_t bits_lo, uint64_t bits_hi);
/* External MMIO providers: address is normalized physical B32 in B64 storage.
 * Neither CPU context is passed or reachable through this interface.
 * Providers must not access CPU state through globals/retained pointers or run
 * guest callbacks/scheduling. Device effects and pending events are allowed.
 * Status 0 completes exactly once; nonzero status has no effect.
 */
uint32_t reemotion_lowering_template_v1(
    struct ReEmotionMachineV1 *__attribute__((align_value(16))),
    struct ReEmotionEeContextV1 *);
/* Borrows a live, initialized Machine. Accepts cost once; overflow leaves it
 * unchanged, while any failure after acceptance is terminal without replay. */
uint32_t reemotion_stub_consume_v1(struct ReEmotionMachineV1 *, uint64_t);
uint32_t reemotion_stub_quota_events_v1(struct ReEmotionMachineV1 *,
                                        struct ReEmotionEeContextV1 *,
                                        struct ReEmotionEeContextV1 *, uint64_t,
                                        uint32_t, uint32_t, uint32_t, uint32_t,
                                        uint64_t);
uint32_t reemotion_stub_syscall_v2(struct ReEmotionHleMachine *,
                                   struct ReEmotionEeContextV1 *,
                                   uint32_t code20,
                                   struct ReEmotionServiceReplyV1 *);

#include "ee_execution.h"
/* Private fused-code helper. A zero return declines without effects; a
 * successful prefix encodes the original continuation, not a guest ABI. */
typedef uint32_t (*ReEmotionBitstreamQuota)(struct ReEmotionMachineV1 *,
                                            struct ReEmotionEeContextV1 *,
                                            struct ReEmotionEeContextV1 *,
                                            uint64_t, uint32_t, uint32_t,
                                            uint32_t, uint32_t, uint64_t);
uint32_t reemotion_stub_bitstream_refill_v1(struct ReEmotionEeContextV1 *,
                                            struct ReEmotionMachineV1 *,
                                            struct ReEmotionEeContextV1 *,
                                            const uint64_t *, uint32_t,
                                            ReEmotionBitstreamQuota);

#ifdef __cplusplus
}
#endif
#undef REEMOTION_STUB_ASSERT
#undef REEMOTION_STUB_ALIGNOF
#endif
