#ifndef REEMOTION_HLE_ABI_H
#define REEMOTION_HLE_ABI_H
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/runtime/ee_context.h"
#ifdef __cplusplus
extern "C" {
#define REEMOTION_HLE_ASSERT static_assert
#define REEMOTION_HLE_ALIGNOF alignof
#else
#define REEMOTION_HLE_ASSERT _Static_assert
#define REEMOTION_HLE_ALIGNOF _Alignof
#endif

/* Opaque, independent of MemoryViewV1. Runtime owns its identity/lifetime. */
struct ReEmotionHleMachine;
struct ReEmotionMachineV1;
/* Explicit CPU handoff after committed work. Preserves the interrupted CPU;
 * device/handler effects survive a terminal failure. Never called by MMIO. */
uint32_t reemotion_ee_interrupt_v1(struct ReEmotionMachineV1 *,
                                   struct ReEmotionEeContextV1 *);
enum {
  REEMOTION_HLE_RESUME = 0,
  REEMOTION_HLE_DISPATCH = 1,
  REEMOTION_HLE_GUEST_FAULT = 2,
  REEMOTION_HLE_UNSUPPORTED = 3,
  REEMOTION_HLE_HOST_FAILURE = 4,
  REEMOTION_HLE_TERMINATED = 5,
  REEMOTION_HLE_NOT_STARTED = 0,
  REEMOTION_HLE_COMPLETED = 1,
  REEMOTION_HLE_PENDING = 2,
  REEMOTION_HLE_CONTEXT_WRITTEN = 1,
  REEMOTION_HLE_MAPPING_CHANGED = 2,
  REEMOTION_HLE_CODE_CHANGED = 4,
  REEMOTION_HLE_EVENT_DUE = 8
};
struct __attribute__((aligned(REEMOTION_SERVICE_REPLY_ALIGNMENT)))
ReEmotionServiceReplyV1 {
  uint32_t struct_bytes, abi_version, progress, payload;
  uint64_t result_lo, result_hi, operation_token, wait_ticks;
  uint32_t flags, detail_code;
  uint64_t reserved;
};
REEMOTION_HLE_ASSERT(sizeof(struct ReEmotionServiceReplyV1) ==
                         REEMOTION_SERVICE_REPLY_BYTES,
                     "service reply size");
REEMOTION_HLE_ASSERT(REEMOTION_HLE_ALIGNOF(struct ReEmotionServiceReplyV1) ==
                         REEMOTION_SERVICE_REPLY_ALIGNMENT,
                     "service reply alignment");
#define REEMOTION_REPLY_OFFSET(field, offset)                                  \
  REEMOTION_HLE_ASSERT(offsetof(struct ReEmotionServiceReplyV1, field) ==      \
                           offset,                                             \
                       "reply offset: " #field)
REEMOTION_REPLY_OFFSET(struct_bytes, 0);
REEMOTION_REPLY_OFFSET(abi_version, 4);
REEMOTION_REPLY_OFFSET(progress, 8);
REEMOTION_REPLY_OFFSET(payload, 12);
REEMOTION_REPLY_OFFSET(result_lo, 16);
REEMOTION_REPLY_OFFSET(result_hi, 24);
REEMOTION_REPLY_OFFSET(operation_token, 32);
REEMOTION_REPLY_OFFSET(wait_ticks, 40);
REEMOTION_REPLY_OFFSET(flags, 48);
REEMOTION_REPLY_OFFSET(detail_code, 52);
REEMOTION_REPLY_OFFSET(reserved, 56);
#undef REEMOTION_REPLY_OFFSET

/* New signature8, distinct from the three-pointer signature1 draft.
 * code20 is NOT the selector: selector = context->gpr[3].low32.
 * Arguments/results use service-specific guest registers and checked guest
 * memory. Only the shared context is exposed. No retained stack reply pointers.
 * NotStarted has no effects; Pending owns persistent work and requires
 * Dispatch. Completed retires once, including Terminated; no host-process exit
 * is implied.
 */
uint32_t reemotion_ee_syscall_v2(struct ReEmotionHleMachine *,
                                 struct ReEmotionEeContextV1 *, uint32_t code20,
                                 struct ReEmotionServiceReplyV1 *);
/* Direct services never receive a CPU pointer. Reply version0x10001 uses
 * payload1/result_lo for signed-B32 v0 writeback; otherwise payload/result are
 * zero. Only synchronous NotStarted/Completed outcomes are supported. */
#define REEMOTION_HLE_DIRECT_REPLY_VERSION 0x10001u
#define REEMOTION_HLE_ARGS_0
#define REEMOTION_HLE_ARGS_1 , uint32_t
#define REEMOTION_HLE_ARGS_2 , uint32_t, uint32_t
#define REEMOTION_HLE_ARGS_5 , uint32_t, uint32_t, uint32_t, uint32_t, uint32_t
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  uint32_t reemotion_hle_##name##_v1(struct ReEmotionHleMachine *, uint64_t,   \
                                     uint64_t REEMOTION_HLE_ARGS_##count,      \
                                     struct ReEmotionServiceReplyV1 *);
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
#undef REEMOTION_HLE_ARGS_0
#undef REEMOTION_HLE_ARGS_1
#undef REEMOTION_HLE_ARGS_2
#undef REEMOTION_HLE_ARGS_5
#ifdef __cplusplus
}
#endif
#undef REEMOTION_HLE_ASSERT
#undef REEMOTION_HLE_ALIGNOF
#endif
