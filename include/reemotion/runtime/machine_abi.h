#ifndef REEMOTION_MACHINE_ABI_H
#define REEMOTION_MACHINE_ABI_H
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/runtime/cop0_state.h"
#include <stddef.h>
#include <stdint.h>

struct ReEmotionMemoryViewV1;
struct ReEmotionHleMachine;
struct ReEmotionEeContextV1;
/* Private execution-owner dispatch binding. Fault handling only sets dirty;
 * callbacks run at ordinary guest execution boundaries, outside the signal. */
struct ReEmotionEeCodeStateV1 {
  uint64_t epoch;
  uint32_t manual, reserved;
  void *owner;
  uint32_t (*validate)(void *, uint32_t image, uint32_t pc);
  volatile int32_t *dirty;
};

/* Signature26 receives one immutable, owner-stack binding per call. Retained
 * frames keep it alive; no process/global guest base is patched. */
struct ReEmotionEeBindingV1 {
  uint32_t base, bytes, entry_offset, stage;
};
/* Native signatures17/26 pass this instance and the separate EE context.
 * Pointers borrow Runtime-owned storage that outlives every native/IR call.
 * Only the execution owner updates cost/boundary; eight units equal one
 * estimated EE tick. CPU state remains outside the memory view. */
struct __attribute__((aligned(REEMOTION_MACHINE_ALIGNMENT)))
ReEmotionMachineV1 {
  struct ReEmotionMemoryViewV1 *memory;
  struct ReEmotionHleMachine *hle;
  uint64_t ee_cost_fp8;
  uint64_t ee_next_boundary_fp8;
  void *clock_service;
  uint64_t reserved;
  struct ReEmotionCop0StateV1 *cop0;
  /* Device-owned, controller-masked INTC/DMAC lines (Status bits10/11).
   * A pending line survives CPU masking until an explicit CPU handoff. */
  uint64_t ee_interrupt_pending;
  struct ReEmotionEeCodeStateV1 *code;
  uint64_t reserved2;
};
#define REEMOTION_EE_INTERRUPT_LINES UINT64_C(0xc00)

#ifdef __cplusplus
#define REEMOTION_MACHINE_ASSERT static_assert
#define REEMOTION_MACHINE_ALIGNOF alignof
extern "C" {
#else
#define REEMOTION_MACHINE_ASSERT _Static_assert
#define REEMOTION_MACHINE_ALIGNOF _Alignof
#endif
REEMOTION_MACHINE_ASSERT(sizeof(struct ReEmotionEeBindingV1) ==
                             REEMOTION_EE_BINDING_BYTES,
                         "EE binding size");
REEMOTION_MACHINE_ASSERT(
    REEMOTION_MACHINE_ALIGNOF(struct ReEmotionEeBindingV1) ==
        REEMOTION_EE_BINDING_ALIGNMENT,
    "EE binding alignment");
REEMOTION_MACHINE_ASSERT(offsetof(struct ReEmotionEeBindingV1, base) == 0 &&
                             offsetof(struct ReEmotionEeBindingV1, bytes) ==
                                 4 &&
                             offsetof(struct ReEmotionEeBindingV1,
                                      entry_offset) == 8 &&
                             offsetof(struct ReEmotionEeBindingV1, stage) == 12,
                         "EE binding field offsets");
REEMOTION_MACHINE_ASSERT(sizeof(void *) == 8, "Machine LP64 pointers");
REEMOTION_MACHINE_ASSERT(sizeof(struct ReEmotionMachineV1) ==
                             REEMOTION_MACHINE_BYTES,
                         "Machine layout5 size");
REEMOTION_MACHINE_ASSERT(REEMOTION_MACHINE_ALIGNOF(struct ReEmotionMachineV1) ==
                             REEMOTION_MACHINE_ALIGNMENT,
                         "Machine layout5 alignment");
#define CHECK_MACHINE_OFFSET(field, offset)                                    \
  REEMOTION_MACHINE_ASSERT(offsetof(struct ReEmotionMachineV1, field) ==       \
                               offset,                                         \
                           "Machine offset: " #field)
CHECK_MACHINE_OFFSET(memory, 0);
CHECK_MACHINE_OFFSET(hle, 8);
CHECK_MACHINE_OFFSET(ee_cost_fp8, 16);
CHECK_MACHINE_OFFSET(ee_next_boundary_fp8, 24);
CHECK_MACHINE_OFFSET(clock_service, 32);
CHECK_MACHINE_OFFSET(reserved, 40);
CHECK_MACHINE_OFFSET(cop0, 48);
CHECK_MACHINE_OFFSET(ee_interrupt_pending, 56);
CHECK_MACHINE_OFFSET(code, 64);
CHECK_MACHINE_OFFSET(reserved2, 72);
#undef CHECK_MACHINE_OFFSET
REEMOTION_MACHINE_ASSERT(sizeof(struct ReEmotionEeCodeStateV1) ==
                             REEMOTION_EE_CODE_STATE_BYTES,
                         "EE code state size");
REEMOTION_MACHINE_ASSERT(
    REEMOTION_MACHINE_ALIGNOF(struct ReEmotionEeCodeStateV1) ==
        REEMOTION_EE_CODE_STATE_ALIGNMENT,
    "EE code state alignment");
#define CHECK_CODE_OFFSET(field, offset)                                       \
  REEMOTION_MACHINE_ASSERT(offsetof(struct ReEmotionEeCodeStateV1, field) ==   \
                               offset,                                         \
                           "EE code state offset: " #field)
CHECK_CODE_OFFSET(epoch, 0);
CHECK_CODE_OFFSET(manual, 8);
CHECK_CODE_OFFSET(reserved, 12);
CHECK_CODE_OFFSET(owner, 16);
CHECK_CODE_OFFSET(validate, 24);
CHECK_CODE_OFFSET(dirty, 32);
#undef CHECK_CODE_OFFSET

/* Signature18: called only at an exhausted boundary, never to publish CPU
 * state or invoke callbacks. Success moves the boundary past current cost;
 * failure is terminal and cannot undo or replay the accepted cost. Runtime
 * retains no caller pointers beyond the synchronous call. */
uint32_t reemotion_ee_clock_v2(struct ReEmotionMachineV1 *);
/* Compiler-proven EE polling wait. Advance one real device boundary and
 * account the skipped execution interval as idle, never as retired work. */
uint32_t reemotion_ee_intc_wait_v1(struct ReEmotionMachineV1 *);
/* Bounded compiler-proven polling. accepted receives actual idle cost even
 * when device advancement fails; no CPU context is retained or modified. */
uint32_t reemotion_ee_poll_wait_v1(struct ReEmotionMachineV1 *,
                                   uint64_t max_cost, uint64_t *accepted);
#ifdef __cplusplus
}
#endif
#undef REEMOTION_MACHINE_ASSERT
#undef REEMOTION_MACHINE_ALIGNOF
#endif
