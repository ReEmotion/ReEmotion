#ifndef REEMOTION_EE_EXECUTION_H
#define REEMOTION_EE_EXECUTION_H

/* Package-local helpers, not Runtime imports. All pointers are borrowed for
 * the call. Entry clones into local; only explicit handoff exposes shared.
 * Ownership is specified in
 * doc/development.md#stub-and-lowering-responsibilities. */
uint32_t reemotion_stub_entry_v1(struct ReEmotionMachineV1 *machine,
                                 struct ReEmotionEeContextV1 *shared,
                                 struct ReEmotionEeContextV1 *local,
                                 uint32_t entry_pc, uint32_t has_syscall);
uint32_t reemotion_stub_relative_entry_v1(
    struct ReEmotionMachineV1 *, struct ReEmotionEeContextV1 *,
    struct ReEmotionEeContextV1 *, const struct ReEmotionEeBindingV1 *,
    const uint32_t *, uint32_t, uint32_t source_bytes, uint32_t has_syscall);
uint32_t reemotion_stub_relative_base_v1(const struct ReEmotionEeBindingV1 *);
void reemotion_stub_zero_v1(struct ReEmotionEeContextV1 *context);
void reemotion_stub_position_v1(struct ReEmotionEeContextV1 *context,
                                uint32_t pc, uint32_t flags, uint32_t branch_pc,
                                uint64_t target);
uint32_t reemotion_stub_access_v1(const struct ReEmotionEeContextV1 *context,
                                  uint64_t required, uint64_t enabled);
uint32_t reemotion_stub_memory_status_v1(uint32_t status);
uint32_t reemotion_stub_quota_point_v1(struct ReEmotionMachineV1 *,
                                       struct ReEmotionEeContextV1 *,
                                       struct ReEmotionEeContextV1 *,
                                       uint64_t cost, uint32_t position,
                                       uint32_t pc, uint32_t flags,
                                       uint32_t branch_pc, uint64_t target);
uint32_t reemotion_stub_vu_status_v1(uint32_t status, uint32_t committed);
/* Publishes/reloads exactly once; reply progress determines retirement even
 * when the returned action stops this native call chain. */
uint32_t reemotion_stub_syscall_handoff_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared, uint32_t code20,
    struct ReEmotionServiceReplyV1 *reply);
/* Direct helpers borrow Machine/local/shared/reply. Only blocking adapters
 * synchronize shared sequencing; local banks never cross a Runtime boundary. */
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  uint32_t reemotion_stub_hle_##name##_v1(                                     \
      struct ReEmotionMachineV1 *, struct ReEmotionEeContextV1 *,              \
      struct ReEmotionEeContextV1 *, struct ReEmotionServiceReplyV1 *);
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
uint64_t
reemotion_stub_syscall_cost_v1(const struct ReEmotionServiceReplyV1 *reply,
                               uint64_t cost);
uint32_t
reemotion_stub_vu0_start_register_v1(struct ReEmotionMemoryViewV1 *view,
                                     struct ReEmotionVuReplyV1 *reply);
/* Source mismatch exits before a new guest block. Its expected words include
 * the branch slot; an already-running block may finish after source changes. */
uint32_t reemotion_stub_code_point_v1(struct ReEmotionMachineV1 *,
                                      struct ReEmotionEeContextV1 *local,
                                      struct ReEmotionEeContextV1 *shared,
                                      const uint32_t *expected, uint32_t count,
                                      uint32_t pc, uint32_t flags,
                                      uint32_t branch_pc, uint64_t target,
                                      uint64_t prefix, uint32_t source_bank,
                                      uint32_t source_offset);

#endif
