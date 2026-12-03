/* Entry and CPU-observing handoffs are kept in C so Clang owns their IR. */
extern inline void
reemotion_stub_zero_v1(struct ReEmotionEeContextV1 *context) {
  context->gpr[0] = 0;
}

extern inline void
reemotion_stub_position_v1(struct ReEmotionEeContextV1 *context, uint32_t pc,
                           uint32_t flags, uint32_t branch_pc,
                           uint64_t target) {
  /* Preserve full indirect targets across slots and Dispatch. pc is advisory
   * while flags6 still requires full-width instruction-fetch validation. */
  context->pc = pc;
  context->control_flags = flags;
  context->branch_pc = (flags & 1) ? branch_pc : 0;
  context->after_delay_pc = (flags & 1) ? (uint32_t)target : 0;
  context->captured_target = flags ? target : 0;
}

/* Host architectural registers are never guest RAM. Prove the disjointness
 * once at native admission so LLVM can retain registers across ordinary guest
 * backing accesses. Pointer arithmetic is unsigned and checked before overlap
 * comparisons; missing optional backings remain legal for arithmetic callers.
 */
static inline uint32_t reemotion_cpu_range_disjoint(uintptr_t cpu,
                                                    uintptr_t backing,
                                                    uintptr_t bytes) {
  if (!backing)
    return 1;
  return cpu <= UINTPTR_MAX - sizeof(struct ReEmotionEeContextV1) &&
         backing <= UINTPTR_MAX - bytes &&
         (cpu + sizeof(struct ReEmotionEeContextV1) <= backing ||
          backing + bytes <= cpu);
}
static inline uint32_t
reemotion_control_range_disjoint(uintptr_t control, uintptr_t control_bytes,
                                 uintptr_t backing, uintptr_t backing_bytes) {
  if (!backing)
    return 1;
  return control <= UINTPTR_MAX - control_bytes &&
         backing <= UINTPTR_MAX - backing_bytes &&
         (control + control_bytes <= backing ||
          backing + backing_bytes <= control);
}
static inline uint32_t
reemotion_control_backing_disjoint(uintptr_t control, uintptr_t bytes,
                                   const struct ReEmotionMemoryViewV1 *v) {
#define CHECK_CONTROL_BACKING(field, length)                                   \
  reemotion_control_range_disjoint(control, bytes, (uintptr_t)v->field, length)
  return CHECK_CONTROL_BACKING(ram, REEMOTION_STUB_RAM_BYTES) &&
         CHECK_CONTROL_BACKING(scratchpad, REEMOTION_STUB_SPR_BYTES) &&
         CHECK_CONTROL_BACKING(vu0_micro, 4096) &&
         CHECK_CONTROL_BACKING(vu0_data, 4096);
#undef CHECK_CONTROL_BACKING
}
static inline uint32_t
reemotion_cpu_backing_disjoint(const struct ReEmotionMachineV1 *machine,
                               const struct ReEmotionEeContextV1 *local,
                               const struct ReEmotionEeContextV1 *shared) {
  if (!machine || !machine->memory || !local || !shared)
    return 0;
  const struct ReEmotionMemoryViewV1 *v = machine->memory;
#define CHECK_CPU_BACKING(field, bytes)                                        \
  (reemotion_cpu_range_disjoint((uintptr_t)local, (uintptr_t)v->field,         \
                                bytes) &&                                      \
   reemotion_cpu_range_disjoint((uintptr_t)shared, (uintptr_t)v->field,        \
                                bytes))
  return CHECK_CPU_BACKING(ram, REEMOTION_STUB_RAM_BYTES) &&
         CHECK_CPU_BACKING(scratchpad, REEMOTION_STUB_SPR_BYTES) &&
         CHECK_CPU_BACKING(vu0_micro, 4096) &&
         CHECK_CPU_BACKING(vu0_data, 4096) &&
         reemotion_control_backing_disjoint((uintptr_t)machine,
                                            sizeof(*machine), v) &&
         reemotion_control_backing_disjoint((uintptr_t)v, sizeof(*v), v) &&
         (!machine->cop0 ||
          reemotion_control_backing_disjoint((uintptr_t)machine->cop0,
                                             sizeof(*machine->cop0), v)) &&
         reemotion_cpu_range_disjoint((uintptr_t)local, (uintptr_t)machine,
                                      sizeof(*machine)) &&
         reemotion_cpu_range_disjoint((uintptr_t)shared, (uintptr_t)machine,
                                      sizeof(*machine)) &&
         reemotion_cpu_range_disjoint((uintptr_t)local, (uintptr_t)v,
                                      sizeof(*v)) &&
         reemotion_cpu_range_disjoint((uintptr_t)shared, (uintptr_t)v,
                                      sizeof(*v)) &&
         (!machine->cop0 ||
          (reemotion_cpu_range_disjoint((uintptr_t)local,
                                        (uintptr_t)machine->cop0,
                                        sizeof(*machine->cop0)) &&
           reemotion_cpu_range_disjoint((uintptr_t)shared,
                                        (uintptr_t)machine->cop0,
                                        sizeof(*machine->cop0))));
#undef CHECK_CPU_BACKING
}

/* Only module/thread/callback startup roots are admitted. Suspended threads
 * return through their saved host calls and never pass through this dispatcher.
 */
extern inline uint32_t
reemotion_stub_entry_stage_v1(const struct ReEmotionMemoryViewV1 *view) {
  return view && view->mapping ? view->mapping->stage : UINT32_MAX;
}
/* Lowering emits this private table in (PC, stage) order. Membership is an
 * admission check, not guest execution: avoid rescanning every compiled root
 * whenever Runtime resumes a thread or returns from a service. */
static inline uint32_t reemotion_stub_entry_contains_v1(const uint32_t *entries,
                                                        uint32_t count,
                                                        uint32_t pc,
                                                        uint32_t stage) {
  uint32_t lo = 0, hi = count;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const uint32_t candidate = entries[2 * mid];
    if (candidate < pc || (candidate == pc && entries[2 * mid + 1] < stage))
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < count && entries[2 * lo] == pc && entries[2 * lo + 1] == stage;
}
extern inline uint32_t
reemotion_stub_entry_pc_v1(const struct ReEmotionMachineV1 *machine,
                           const struct ReEmotionEeContextV1 *context,
                           const uint32_t *entries, uint32_t count) {
  if (!machine || !context)
    return UINT32_MAX;
  const uint32_t stage = reemotion_stub_entry_stage_v1(machine->memory);
  return reemotion_stub_entry_contains_v1(entries, count, context->pc, stage)
             ? context->pc
             : UINT32_MAX;
}

extern inline uint32_t
reemotion_stub_entry_v1(struct ReEmotionMachineV1 *machine,
                        struct ReEmotionEeContextV1 *shared,
                        struct ReEmotionEeContextV1 *local, uint32_t entry_pc,
                        uint32_t has_syscall) {
  if (!machine || !machine->memory || machine->reserved ||
      (machine->ee_interrupt_pending & ~REEMOTION_EE_INTERRUPT_LINES) ||
      !machine->ee_next_boundary_fp8 || !shared || !local)
    return 4;
  if (!reemotion_cpu_backing_disjoint(machine, local, shared))
    return 4;
  clone_context(local, shared);
  if (local->layout_id != REEMOTION_EE_CONTEXT_LAYOUT ||
      local->struct_bytes != REEMOTION_EE_CONTEXT_BYTES)
    return 4;
  if (local->control_flags || !(local->state_features & 1) ||
      (has_syscall && local->pending_operation))
    return 3;
  reemotion_stub_zero_v1(local);
  if (entry_pc == UINT32_MAX || local->pc != entry_pc) {
    reemotion_stub_position_v1(local, local->pc, 0, 0, 0);
    sync_context(shared, local);
    return 1;
  }
  const uint32_t fetch = reemotion_stub_fetch_v1(machine, local->pc);
  if (fetch) {
    sync_context(shared, local);
    return fetch;
  }
  return 0;
}

extern inline uint32_t
reemotion_stub_relative_base_v1(const struct ReEmotionEeBindingV1 *binding) {
  return binding->base;
}
extern inline uint32_t reemotion_stub_relative_entry_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *shared,
    struct ReEmotionEeContextV1 *local,
    const struct ReEmotionEeBindingV1 *binding, const uint32_t *entries,
    uint32_t count, uint32_t source_bytes, uint32_t has_syscall) {
  if (!machine || !shared || !binding || (binding->base & 3) ||
      binding->bytes != source_bytes || binding->entry_offset >= source_bytes ||
      (binding->entry_offset & 3) ||
      (uint64_t)binding->base + source_bytes > (UINT64_C(1) << 32) ||
      binding->stage != reemotion_stub_entry_stage_v1(machine->memory) ||
      shared->pc != binding->base + binding->entry_offset)
    return 3;
  if (!reemotion_stub_entry_contains_v1(entries, count, binding->entry_offset,
                                        binding->stage))
    return 3;
  uint32_t offset;
  const uint32_t bank = reemotion_view_address(machine->memory, binding->base,
                                               source_bytes, 1, &offset);
  if (bank != 1 && bank != 2)
    return 3;
  return reemotion_stub_entry_v1(machine, shared, local, shared->pc,
                                 has_syscall);
}

extern inline uint32_t
reemotion_stub_access_v1(const struct ReEmotionEeContextV1 *context,
                         uint64_t required, uint64_t enabled) {
  /* Unbound is Unsupported, disabled requests CoprocessorUnusable. Neither
   * case changes CPU state or retires the rejected instruction. */
  if ((context->state_features & required) != required)
    return 3;
  return (context->state_features & enabled) ? 0 : 2;
}

extern inline uint32_t reemotion_stub_memory_status_v1(uint32_t status) {
  return status <= 4 ? status : 4;
}

extern inline uint32_t reemotion_stub_quota_point_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared, uint64_t cost, uint32_t position,
    uint32_t pc, uint32_t flags, uint32_t branch_pc, uint64_t target) {
  /* Cost belongs to committed guest effects. Failure publishes the continuation
   * once and terminates the chain; it is never a retryable Dispatch. */
  if (!reemotion_stub_consume_v1(machine, cost))
    return 0;
  if (position)
    reemotion_stub_position_v1(local, pc, flags, branch_pc, target);
  reemotion_stub_zero_v1(local);
  sync_context(shared, local);
  return 4;
}

__attribute__((noinline, cold)) uint32_t reemotion_stub_quota_events_slow_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared, uint64_t cost, uint32_t position,
    uint32_t pc, uint32_t flags, uint32_t branch_pc, uint64_t target) {
  const uint64_t boundary = machine->ee_next_boundary_fp8;
  const uint32_t status = reemotion_stub_quota_point_v1(
      machine, local, shared, cost, position, pc, flags, branch_pc, target);
  /* Failure-prefix markers have no outgoing continuation. Do not interrupt
   * an instruction that already failed or a captured but unfinished slot. */
  if (status || !position || flags ||
      (machine->ee_cost_fp8 < boundary &&
       !reemotion_ee_interrupt_ready(machine)))
    return status;
  reemotion_stub_position_v1(local, pc, 0, 0, 0);
  reemotion_stub_zero_v1(local);
  sync_context(shared, local);
  struct ReEmotionMemoryViewV1 *view = machine->memory;
  struct ReEmotionMappingStateV1 *mapping = view->mapping;
  const uint64_t identity = mapping->identity;
  const uint32_t stage = mapping->stage;
  struct ReEmotionCop0StateV1 *cop0 = machine->cop0;
  const uint8_t *ram = view->ram, *spr = view->scratchpad;
  const uint32_t reserved = view->reserved;
  const uint32_t protected_count = view->protected_count;
  const void *protected_ranges = view->protected_ranges;
  const uint32_t asid = cop0 ? cop0->entry_hi & 255 : 0;
  /* Runtime preserves this CPU frame. Handler memory/device effects and cost
   * remain committed even if the callback cannot return. */
  const uint32_t delivered = reemotion_ee_interrupt_v1(machine, shared);
  if (!reemotion_cpu_backing_disjoint(machine, local, shared))
    return 4;
  local->service_sequence = shared->service_sequence;
  local->state_features = shared->state_features;
  return delivered || machine->memory != view || view->mapping != mapping ||
                 mapping->identity != identity || mapping->stage != stage ||
                 machine->cop0 != cop0 || view->ram != ram ||
                 view->scratchpad != spr || view->reserved != reserved ||
                 view->protected_count != protected_count ||
                 view->protected_ranges != protected_ranges ||
                 (cop0 && ((cop0->entry_hi & 255) != asid ||
                           !reemotion_cop0_bank_valid(cop0)))
             ? 4
             : 0;
}

extern inline uint32_t reemotion_stub_vu_status_v1(uint32_t status,
                                                   uint32_t committed) {
  /* After a device read, even Unsupported cannot be a retryable outcome. */
  return status == 0 ? 0 : (!committed && status == 3 ? 3 : 4);
}

extern inline __attribute__((always_inline)) uint32_t
reemotion_stub_quota_events_v1(struct ReEmotionMachineV1 *machine,
                               struct ReEmotionEeContextV1 *local,
                               struct ReEmotionEeContextV1 *shared,
                               uint64_t cost, uint32_t position, uint32_t pc,
                               uint32_t flags, uint32_t branch_pc,
                               uint64_t target) {
  const uint64_t previous = machine->ee_cost_fp8;
  if (cost <= UINT64_MAX - previous &&
      previous + cost < machine->ee_next_boundary_fp8 &&
      (!position || flags || !reemotion_ee_interrupt_ready(machine))) {
    machine->ee_cost_fp8 = previous + cost;
    return 0;
  }
  return reemotion_stub_quota_events_slow_v1(
      machine, local, shared, cost, position, pc, flags, branch_pc, target);
}

extern inline uint32_t reemotion_stub_syscall_handoff_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared, uint32_t code20,
    struct ReEmotionServiceReplyV1 *reply) {
  __builtin_memset(reply, 0, sizeof(*reply));
  reply->progress = 3; /* A pre-call failure does not retire a syscall. */
  if (local->service_sequence == UINT64_MAX)
    return REEMOTION_HLE_HOST_FAILURE;
  const uint64_t sequence = local->service_sequence++;
  const uint64_t identity = local->context_id;
  const uint64_t lifecycle = local->lifecycle_generation;
  const uint64_t generation = local->control_generation;
  const uint32_t pc = local->pc, flags = local->control_flags;
  const uint32_t branch_pc = local->branch_pc, after = local->after_delay_pc;
  const uint64_t target = local->captured_target;
  struct ReEmotionMappingStateV1 *mapping = machine->memory->mapping;
  const uint64_t mapping_identity = mapping ? mapping->identity : 0;
  const uint32_t mapping_phase = mapping ? mapping->stage : 0;
  struct ReEmotionMemoryViewV1 *view = machine->memory;
  struct ReEmotionCop0StateV1 *cop0 = machine->cop0;
  const uint8_t *ram = view->ram, *spr = view->scratchpad;
  const uint32_t reserved = view->reserved;
  const uint32_t protected_count = view->protected_count;
  const void *protected_ranges = view->protected_ranges;
  const uint32_t asid = cop0 ? cop0->entry_hi & 255 : 0;
  reemotion_stub_zero_v1(local);
  sync_context(shared, local);
  const uint32_t action =
      reemotion_stub_syscall_v2(machine->hle, shared, code20, reply);
  /* Reload on every outcome: committed provider effects cannot be replayed or
   * replaced with the pre-call local register values. Only shared escapes. */
  clone_context(local, shared);
  reemotion_stub_zero_v1(local);
  if (!reemotion_cpu_backing_disjoint(machine, local, shared))
    return 4;
  if (!mapping || machine->memory != view || view->mapping != mapping ||
      mapping->identity != mapping_identity ||
      mapping->stage != mapping_phase || machine->cop0 != cop0 ||
      view->ram != ram || view->scratchpad != spr ||
      view->reserved != reserved || view->protected_count != protected_count ||
      view->protected_ranges != protected_ranges ||
      (cop0 &&
       ((cop0->entry_hi & 255) != asid || !reemotion_cop0_bank_valid(cop0)))) {
    sync_context(shared, local);
    return 4; /* A completed service must never be replayed after corruption. */
  }
  const uint32_t unchanged =
      mapping && machine->memory->mapping == mapping &&
      mapping->identity == mapping_identity &&
      mapping->stage == mapping_phase && identity == local->context_id &&
      lifecycle == local->lifecycle_generation &&
      generation == local->control_generation && pc == local->pc &&
      flags == local->control_flags && branch_pc == local->branch_pc &&
      after == local->after_delay_pc && target == local->captured_target;
  if (reply->progress == REEMOTION_HLE_NOT_STARTED &&
      local->service_sequence != sequence + 1) {
    /* Idle callbacks can finish services before the outer wait fails. Their
     * sequence cannot be rolled back or offered to fallback as retryable. */
    reply->progress = 3;
    return REEMOTION_HLE_HOST_FAILURE;
  }
  if (reply->progress == REEMOTION_HLE_NOT_STARTED)
    local->service_sequence = sequence;
  if (reply->progress == REEMOTION_HLE_COMPLETED && unchanged) {
    local->pending_operation = 0;
    reemotion_stub_position_v1(local, (flags & 1) ? (uint32_t)target : pc + 4,
                               (flags & 4) ? 6 : 0, 0, target);
  } else if (reply->progress == REEMOTION_HLE_PENDING)
    local->pending_operation = reply->operation_token;
  if (action == REEMOTION_HLE_RESUME &&
      (reply->progress != REEMOTION_HLE_COMPLETED || !unchanged ||
       (reply->flags & REEMOTION_HLE_EVENT_DUE)))
    return REEMOTION_HLE_DISPATCH;
  return action;
}

extern inline uint64_t
reemotion_stub_syscall_cost_v1(const struct ReEmotionServiceReplyV1 *reply,
                               uint64_t cost) {
  return reply->progress == REEMOTION_HLE_COMPLETED ? cost : 0;
}

extern inline uint32_t
reemotion_stub_vu0_start_register_v1(struct ReEmotionMemoryViewV1 *view,
                                     struct ReEmotionVuReplyV1 *reply) {
  uint32_t index = 0;
  const uint32_t status = reemotion_vu0_control_read_v1(view, 27, 0, &index);
  if (status)
    return reemotion_stub_vu_status_v1(status, 0);
  if (index > 511)
    return 3;
  return reemotion_stub_vu0_start_v1(view, index * 8, reply);
}

#include "ee_code_pages.h"

/* A code guard is not a pacing checkpoint. Only an actual source mismatch
 * publishes state and charges the already committed prefix. The signal sets
 * dirty only; all ordinary bookkeeping happens here on the execution owner. */
__attribute__((cold)) uint32_t reemotion_stub_code_mismatch_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *local,
    struct ReEmotionEeContextV1 *shared, uint32_t pc, uint32_t flags,
    uint32_t branch_pc, uint64_t target, uint64_t prefix) {
  reemotion_stub_position_v1(local, pc, flags, branch_pc, target);
  uint32_t status = 0;
  if (prefix)
    status = reemotion_stub_quota_point_v1(machine, local, shared, prefix, 0, 0,
                                           0, 0, 0);
  sync_context(shared, local);
  return status ? status : 1;
}

__attribute__((noinline)) uint32_t reemotion_stub_code_check_v1(
    struct ReEmotionMachineV1 *machine, const uint32_t *expected,
    uint32_t count, uint32_t pc) {
  struct ReEmotionEeCodeStateV1 *code = machine->code;
  if (!code)
    return 0;
  if (*code->dirty) {
    *code->dirty = 0;
    code->manual = 1;
    ++code->epoch;
  }
  if (!code->manual)
    return 0;
  // Written pages stay writable: compare on every block admission, even if
  // no new protection fault advanced the epoch. Mapping boundaries are legal.
  for (uint32_t n = 0; n < count; ++n) {
    const uint64_t address = (uint64_t)pc + (uint64_t)n * 4;
    uint32_t offset;
    const uint32_t bank =
        reemotion_view_address(machine->memory, address, 4, 1, &offset);
    const uint8_t *source = bank == 1   ? machine->memory->ram
                            : bank == 2 ? machine->memory->scratchpad
                                        : 0;
    uint32_t word = 0;
    if (source)
      for (uint32_t i = 0; i < 4; ++i)
        word |= (uint32_t)source[offset + i] << (8 * i);
    if (!source || word != expected[n])
      return 1;
  }
  return 0;
}

/* A protected page still contains the installed primary instruction bytes.
 * Global manual mode may be caused by another page sharing writable data.
 * Trust this proof only with the exact certified mapping and both backings.
 * Unprotected/written pages and mapping-boundary blocks keep full comparison.
 */
static __attribute__((noinline)) uint32_t reemotion_stub_code_pages_clean_v1(
    struct ReEmotionMachineV1 *machine, uint32_t count, uint32_t bank,
    uint32_t offset) {
  const struct ReEmotionEeCodeStateV1 *code = machine->code;
  if (code->reserved != REEMOTION_EE_CODE_PAGES_V1 || !code->dirty || !count ||
      count > UINT32_MAX / 4 || bank < 1 || bank > 2)
    return 0;
  const struct ReEmotionEeCodePagesV1 *proof =
      (const struct ReEmotionEeCodePagesV1 *)(const void *)code->dirty;
  const struct ReEmotionMemoryViewV1 *view = machine->memory;
  if (view != proof->memory || view->mapping != proof->mapping ||
      !view->mapping || view->mapping->identity != proof->mapping_identity ||
      view->mapping->stage_count != 1 || view->mapping->stage ||
      view->ram != proof->backing[0] || view->scratchpad != proof->backing[1])
    return 0;
  const uint32_t bytes = count * 4;
  if (offset > UINT32_MAX - (bytes - 1))
    return 0;
  const uint32_t first = offset >> proof->page_shift;
  const uint32_t last = (offset + bytes - 1) >> proof->page_shift;
  if (last >= proof->page_count[bank - 1])
    return 0;
  const volatile int32_t *pages = proof->pages[bank - 1];
  for (uint32_t page = first; page <= last; ++page)
    if (pages[page] != 1)
      return 0;
  return 1;
}

/* One volatile dirty observation per guest block, including loop backedges.
 * An active block may finish; its successors must validate their whole source.
 */
extern inline __attribute__((always_inline)) uint32_t
reemotion_stub_code_point_v1(struct ReEmotionMachineV1 *machine,
                             struct ReEmotionEeContextV1 *local,
                             struct ReEmotionEeContextV1 *shared,
                             const uint32_t *expected, uint32_t count,
                             uint32_t pc, uint32_t flags, uint32_t branch_pc,
                             uint64_t target, uint64_t prefix,
                             uint32_t source_bank, uint32_t source_offset) {
  const struct ReEmotionEeCodeStateV1 *code = machine->code;
  if (!code ||
      (!*code->dirty &&
       (!code->manual || reemotion_stub_code_pages_clean_v1(
                             machine, count, source_bank, source_offset))))
    return 0;
  if (!reemotion_stub_code_check_v1(machine, expected, count, pc))
    return 0;
  return reemotion_stub_code_mismatch_v1(machine, local, shared, pc, flags,
                                         branch_pc, target, prefix);
}

/* Only emitted for a complete load/mask/NOP/backbranch polling block. The
 * address and taken edge remain dynamic; other MMIO/RAM never takes this path.
 */
extern inline uint32_t
reemotion_stub_intc_wait_v1(struct ReEmotionMachineV1 *machine,
                            uint64_t address, uint32_t waiting) {
  if (!waiting || address != UINT64_C(0x1000f000) ||
      reemotion_ee_interrupt_ready(machine))
    return 0;
  return reemotion_ee_intc_wait_v1(machine);
}

/* A compiler-proven passive GS CSR wait uses the same bounded real-event
 * advancement as INTC. FINISH depends on host completion; other CSR bits,
 * FIFO reads and changing slots cannot authorize it. The literal observed GPR
 * is retained until the next read. */
extern inline uint32_t
reemotion_stub_gs_wait_v1(struct ReEmotionMachineV1 *machine, uint64_t address,
                          uint32_t waiting, uint64_t mask) {
  if (!waiting || address != UINT64_C(0x12001000) || mask != 8 ||
      reemotion_ee_interrupt_ready(machine))
    return 0;
  return reemotion_ee_intc_wait_v1(machine);
}

/* A completed literal iteration established the address and taken BUSY edge.
 * Advance only to one real event, bounded by the next timeout/callback edge.
 * Partial virtual iterations are idle time; only whole skipped iterations
 * change the software counter. Scalar writes preserve both upper B64 lanes. */
extern inline uint32_t reemotion_stub_poll_wait_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *context,
    uint64_t address, uint32_t waiting, uint32_t counter, uint32_t copy,
    uint32_t limit, uint64_t iteration_cost, uint64_t mask, uint64_t expected) {
  if ((mask & UINT64_C(0x80004000)) != UINT64_C(0x80004000) ||
      (expected & UINT64_C(0x80004000)) != UINT64_C(0x80000000) ||
      (expected & ~mask) || !waiting || address != UINT64_C(0x10002010) ||
      reemotion_ee_interrupt_ready(machine))
    return 0;
  const uint64_t count = (uint64_t)context->gpr[counter];
  if (count >= limit || (uint64_t)context->gpr[copy] != count)
    return 0;
  uint64_t accepted = 0;
  const uint32_t status = reemotion_ee_poll_wait_v1(
      machine, (limit - count) * iteration_cost, &accepted);
  const uint64_t iterations = accepted / iteration_cost;
  if (iterations) {
    const unsigned __int128 high = ~((unsigned __int128)UINT64_MAX);
    const uint64_t next = count + iterations;
    context->gpr[counter] = (context->gpr[counter] & high) | next;
    context->gpr[copy] = (context->gpr[copy] & high) | next;
  }
  return status;
}

/* Same timeout proof, with a literal B64 IPU_CMD sign test instead of CTRL.
 * Its BUSY bit is bit63. The wrapper supplies the fixed proven predicate to
 * the common counter/event guard; it never reads or drains a hardware FIFO. */
extern inline uint32_t reemotion_stub_command_wait_v1(
    struct ReEmotionMachineV1 *machine, struct ReEmotionEeContextV1 *context,
    uint64_t address, uint32_t waiting, uint32_t counter, uint32_t copy,
    uint32_t limit, uint64_t iteration_cost) {
  if (address != UINT64_C(0x10002000))
    return 0;
  return reemotion_stub_poll_wait_v1(
      machine, context, UINT64_C(0x10002010), waiting, counter, copy, limit,
      iteration_cost, UINT64_C(0xffffffff80004000),
      UINT64_C(0xffffffff80000000));
}
