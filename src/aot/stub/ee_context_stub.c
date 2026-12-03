#include "ee_context_stub.h"

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "The transitional stub requires a little-endian host"
#endif
#define STUB_INLINE extern inline

STUB_INLINE void clone_context(struct ReEmotionEeContextV1 *destination,
                               const struct ReEmotionEeContextV1 *source) {
  /* Explicit destination avoids target-specific struct-return/sret ABIs.
   * Lowering owns the local copy; LLVM may eliminate unobserved fields. */
  *destination = *source;
}
STUB_INLINE void sync_context(struct ReEmotionEeContextV1 *destination,
                              const struct ReEmotionEeContextV1 *source) {
  /* Publish at an explicit observation/recovery boundary, not every block.
   * Callers must not retain the entry-local source beyond its native frame. */
  *destination = *source;
}

#include "ee_access.h"
#include "static_mapping.h"

/* Private low-RAM shortcut. Native entry validates the complete COP0 bank;
 * COP0 writes and each CPU-observing host return revalidate it. An ordinary
 * MemoryView provider cannot access/mutate CPU/COP0 state. The caller already
 * proves the complete low RAM address/width/permission/extent. Keep current
 * KSU/EXL/ERL eligibility here; do not freeze mutable Status or skip callbacks.
 */
STUB_INLINE uint32_t
reemotion_stub_bound_ram_admitted_v1(const struct ReEmotionCop0StateV1 *bank) {
  if (!bank)
    return 0;
  const uint32_t status = bank->status;
  return !reemotion_cop0_kernel(status) && ((status >> 3) & 3) == 3 ? 4 : 0;
}
STUB_INLINE uint32_t
reemotion_stub_low_ram_admitted_v1(const struct ReEmotionMachineV1 *machine) {
  return reemotion_stub_bound_ram_admitted_v1(machine->cop0);
}

/* External linkage retains these definitions in O0 bitcode. Lowering makes
 * them internal; ordinary inline hints leave the decision to LLVM.
 */
STUB_INLINE uint32_t reemotion_stub_read_static_v1(
    struct ReEmotionMemoryViewV1 *machine,
    const struct ReEmotionMappingRangeV1 *ranges, uint32_t count,
    uint64_t address, uint32_t width, ReEmotionB128 *out_bits) {
  /* Validate the whole extent before touching storage or invoking a provider.
   * A nonzero result leaves output untouched and the access uncommitted. */
  if (width != 1 && width != 2 && width != 4 && width != 8 && width != 16)
    return 3;
  if (address & (width - 1))
    return 2;
  if (!machine || !out_bits || machine->reserved)
    return 4;
  uint32_t offset;
  const uint32_t bank =
      reemotion_map_address(ranges, count, address, width, 4, &offset);
  if (!bank)
    return 2;
  if (bank == 3)
    return reemotion_mmio_read_v1(machine, offset, width, out_bits);
  /* Translation returns a bank-relative offset, not a host pointer. Runtime
   * supplies complete backing arrays that outlive all uses of this view. */
  /* Ordinary banks share checked byte backings with interpretation. The
   * helper never receives CPU state; MMIO cannot modify guest registers. */
  uint8_t *backing = bank == REEMOTION_STUB_RAM        ? machine->ram
                     : bank == REEMOTION_STUB_SPR      ? machine->scratchpad
                     : bank == REEMOTION_STUB_VU_MICRO ? machine->vu0_micro
                                                       : machine->vu0_data;
  if (!backing)
    return 4;
  ReEmotionB128 bits = 0;
  /* Explicit little-endian assembly also works for byte-aligned backing.
   * Publish output only after a successful access, including loads to r0. */
  for (uint32_t i = 0; i < width; ++i)
    bits |= (ReEmotionB128)backing[offset + i] << (8 * i);
  *out_bits = bits;
  return 0;
}

STUB_INLINE uint32_t reemotion_stub_write_static_v1(
    struct ReEmotionMemoryViewV1 *machine,
    const struct ReEmotionMappingRangeV1 *ranges, uint32_t count,
    uint64_t address, uint32_t width, uint64_t bits_lo, uint64_t bits_hi) {
  if (width != 1 && width != 2 && width != 4 && width != 8 && width != 16)
    return 3;
  if (address & (width - 1))
    return 2;
  if (!machine || machine->reserved)
    return 4;
  uint32_t offset;
  const uint32_t bank =
      reemotion_map_address(ranges, count, address, width, 2, &offset);
  if (!bank)
    return 2;
  /* Pass only the store's active bits. Two u64 halves keep the external ABI
   * scalar and avoid target-specific by-value B128 parameter lowering. */
  if (width < 8)
    bits_lo &= (UINT64_C(1) << (width * 8)) - 1;
  if (width < 16)
    bits_hi = 0;
  if (bank == 3)
    return reemotion_mmio_write_v1(machine, offset, width, bits_lo, bits_hi);
  uint8_t *backing = bank == REEMOTION_STUB_RAM        ? machine->ram
                     : bank == REEMOTION_STUB_SPR      ? machine->scratchpad
                     : bank == REEMOTION_STUB_VU_MICRO ? machine->vu0_micro
                                                       : machine->vu0_data;
  if (!backing || (machine->protected_count && !machine->protected_ranges))
    return 4;
  /* Code stores are tracked by the owner page-protection service. Every
   * declared alias reaches this same backing; a write is allowed to finish. */
  const ReEmotionB128 bits =
      (ReEmotionB128)bits_lo | ((ReEmotionB128)bits_hi << 64);
  /* All range checks precede the first byte. Tracking observes the completed
   * store before another compiled guest instruction is accepted. */
  for (uint32_t i = 0; i < width; ++i)
    backing[offset + i] = (uint8_t)(bits >> (8 * i));
  return 0;
}

STUB_INLINE uint32_t reemotion_stub_guest_read_static_v1(
    struct ReEmotionMachineV1 *machine,
    const struct ReEmotionMappingRangeV1 *ranges, uint32_t count,
    uint64_t address, uint32_t width, ReEmotionB128 *out) {
  if (!machine)
    return 4;
  const uint32_t status = reemotion_ee_address_status(machine, address, width);
  return status ? status
                : reemotion_stub_read_static_v1(machine->memory, ranges, count,
                                                address, width, out);
}
STUB_INLINE uint32_t reemotion_stub_guest_write_static_v1(
    struct ReEmotionMachineV1 *machine,
    const struct ReEmotionMappingRangeV1 *ranges, uint32_t count,
    uint64_t address, uint32_t width, uint64_t lo, uint64_t hi) {
  if (!machine)
    return 4;
  const uint32_t status = reemotion_ee_address_status(machine, address, width);
  return status ? status
                : reemotion_stub_write_static_v1(machine->memory, ranges, count,
                                                 address, width, lo, hi);
}
STUB_INLINE uint32_t reemotion_stub_fetch_v1(struct ReEmotionMachineV1 *machine,
                                             uint64_t address) {
  if (address & 3)
    return 2;
  return reemotion_ee_address_status(machine, address, 4);
}

STUB_INLINE uint32_t reemotion_stub_mapping_guard_v1(
    struct ReEmotionMemoryViewV1 *view, uint64_t identity, uint32_t phase) {
  if (!view || view->reserved || view->reserved2 || !view->mapping)
    return 4;
  const struct ReEmotionMappingStateV1 *s = view->mapping;
  if (s->reserved || !s->stages || !s->stage_count ||
      s->stage >= s->stage_count || s->stage_count != s->step_count + 1 ||
      (s->step_count && !s->steps))
    return 4;
  return s->identity == identity && s->stage == phase ? 0 : 3;
}
STUB_INLINE uint32_t reemotion_stub_read_v0(struct ReEmotionMemoryViewV1 *v,
                                            uint64_t address, uint32_t width,
                                            ReEmotionB128 *out) {
  if (!v || !v->mapping || !v->mapping->stages ||
      v->mapping->stage >= v->mapping->stage_count)
    return 4;
  const struct ReEmotionMappingStageV1 *s =
      v->mapping->stages + v->mapping->stage;
  return reemotion_stub_read_static_v1(v, s->ranges, s->count, address, width,
                                       out);
}
STUB_INLINE uint32_t reemotion_stub_write_v0(struct ReEmotionMemoryViewV1 *v,
                                             uint64_t address, uint32_t width,
                                             uint64_t lo, uint64_t hi) {
  if (!v || !v->mapping || !v->mapping->stages ||
      v->mapping->stage >= v->mapping->stage_count)
    return 4;
  const struct ReEmotionMappingStageV1 *s =
      v->mapping->stages + v->mapping->stage;
  return reemotion_stub_write_static_v1(v, s->ranges, s->count, address, width,
                                        lo, hi);
}

/* This body retains the context type in bitcode; lowering replaces the body. */
uint32_t reemotion_lowering_template_v1(struct ReEmotionMachineV1 *machine
                                        __attribute__((align_value(16))),
                                        struct ReEmotionEeContextV1 *context) {
  return context->pc ^ (uint32_t)machine->ee_cost_fp8;
}

/* C owns provider validation as well as charging policy. The optimized AOT
 * fast-path Pass keeps this boundary cold; ordinary LLVM policy decides
 * whether to inline the small consume helper below. */
static inline uint32_t
reemotion_stub_consume_boundary_v1(struct ReEmotionMachineV1 *machine) {
  struct ReEmotionMemoryViewV1 *view = machine->memory;
  struct ReEmotionMappingStateV1 *mapping = view ? view->mapping : 0;
  const uint64_t identity = mapping ? mapping->identity : 0;
  const uint32_t phase = mapping ? mapping->stage : 0;
  const uint8_t *ram = view ? view->ram : 0, *spr = view ? view->scratchpad : 0,
                *micro = view ? view->vu0_micro : 0,
                *data = view ? view->vu0_data : 0;
  const struct ReEmotionCop0StateV1 *cop0 = machine->cop0;
  const uint32_t reserved = view ? view->reserved : 0;
  const uint32_t protected_count = view ? view->protected_count : 0;
  const void *protected_ranges = view ? view->protected_ranges : 0;
  const uint32_t status = reemotion_ee_clock_v2(machine);
  if (machine->cop0 && !reemotion_cop0_bank_valid(machine->cop0))
    return 4;
  /* The cost belongs to completed work even if waiting fails. A provider that
   * reports success without advancing the boundary would repeatedly re-enter
   * Runtime; reject that contract violation without resetting the cost. */
  if (status || machine->ee_next_boundary_fp8 <= machine->ee_cost_fp8 ||
      machine->memory != view || machine->cop0 != cop0 ||
      (view && (view->mapping != mapping || view->ram != ram ||
                view->scratchpad != spr || view->vu0_micro != micro ||
                view->vu0_data != data || view->reserved != reserved ||
                view->protected_count != protected_count ||
                view->protected_ranges != protected_ranges)) ||
      (mapping && (mapping->identity != identity || mapping->stage != phase)))
    return REEMOTION_RUNTIME_HOST_FAILURE;
  return REEMOTION_RUNTIME_COMPLETED;
}

/* Retain an ordinary inline definition in the seed. The optimizer chooses
 * inlining; under budget there is no host call, time query or context copy. */
extern inline uint32_t
reemotion_stub_consume_v1(struct ReEmotionMachineV1 *machine,
                          uint64_t block_cost) {
  /* The execution owner supplies a live, initialized Machine for the whole
   * call chain. Entry validates it; quota sites only check changing cost. */
  if (block_cost > UINT64_MAX - machine->ee_cost_fp8)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  machine->ee_cost_fp8 += block_cost;
  if (machine->ee_cost_fp8 < machine->ee_next_boundary_fp8)
    return REEMOTION_RUNTIME_COMPLETED;
  return reemotion_stub_consume_boundary_v1(machine);
}

STUB_INLINE uint32_t reemotion_stub_syscall_v2(
    struct ReEmotionHleMachine *machine, struct ReEmotionEeContextV1 *context,
    uint32_t code20, struct ReEmotionServiceReplyV1 *reply) {
  __builtin_memset(reply, 0, sizeof(*reply));
  reply->struct_bytes = REEMOTION_SERVICE_REPLY_BYTES;
  reply->abi_version = 0x10000;
  if (!machine || !context || code20 > 0xfffff ||
      context->layout_id != REEMOTION_EE_CONTEXT_LAYOUT ||
      context->struct_bytes != REEMOTION_EE_CONTEXT_BYTES)
    return REEMOTION_HLE_HOST_FAILURE;
  const uint32_t action =
      reemotion_ee_syscall_v2(machine, context, code20, reply);
  /* This helper receives shared published state, never the local clone.
   * The execution handoff helper checks identity/control and reloads state;
   * lowering selects the continuation from its explicit result.
   */
  /* Progress distinguishes committed work from a retryable NotStarted call.
   * Reject contradictory replies rather than risking duplicate guest effects.
   */
  if (reply->struct_bytes != REEMOTION_SERVICE_REPLY_BYTES ||
      reply->abi_version != 0x10000 || reply->reserved || reply->payload ||
      reply->result_lo || reply->result_hi || (reply->flags & ~15u) ||
      action > REEMOTION_HLE_TERMINATED ||
      reply->progress > REEMOTION_HLE_PENDING)
    goto invalid_reply;
  if (reply->progress == REEMOTION_HLE_NOT_STARTED &&
      (action == REEMOTION_HLE_RESUME || action == REEMOTION_HLE_TERMINATED ||
       reply->operation_token || reply->flags || reply->wait_ticks))
    goto invalid_reply;
  if (reply->progress == REEMOTION_HLE_PENDING &&
      (action != REEMOTION_HLE_DISPATCH || !reply->operation_token))
    goto invalid_reply;
  /* Mapping changes and provider-directed code notifications are not part of
   * this reply contract. Ordinary code stores use the owner source tracker. */
  if (reply->flags &
      (REEMOTION_HLE_MAPPING_CHANGED | REEMOTION_HLE_CODE_CHANGED))
    goto invalid_reply;
  context->gpr[0] = 0;
  return action;
invalid_reply:
  /* Invalid post-call metadata cannot undo provider effects. Mark it terminal
   * rather than presenting an apparently retryable NotStarted response. */
  reply->progress =
      3; /* Private invalid-reply marker: never retire or Resume. */
  context->gpr[0] = 0;
  return REEMOTION_HLE_HOST_FAILURE;
}

/* The shared numeric core is compiled into this template, not a Runtime import.
 */
#include "cop1_stub.c"
#include "fp_stub.c"
#include "vu_stub.c"

STUB_INLINE
uint32_t reemotion_stub_vu0_start_v1(struct ReEmotionMemoryViewV1 *view,
                                     uint32_t pc,
                                     struct ReEmotionVuReplyV1 *reply) {
  reply->retired = 0;
  reply->stop_pc = pc;
  reply->reserved = 0;
  return reemotion_vu0_start_v1(view, pc, reply);
}
STUB_INLINE uint32_t
reemotion_stub_vu0_read_v1(struct ReEmotionMemoryViewV1 *view, uint32_t reg,
                           uint32_t interlock, uint32_t *out) {
  return reemotion_vu0_control_read_v1(view, reg, interlock, out);
}
STUB_INLINE uint32_t
reemotion_stub_vu0_write_v1(struct ReEmotionMemoryViewV1 *view, uint32_t reg,
                            uint32_t interlock, uint32_t value) {
  return reemotion_vu0_control_write_v1(view, reg, interlock, value);
}

STUB_INLINE uint32_t reemotion_stub_vu0_vector_read_v1(
    struct ReEmotionMemoryViewV1 *view, uint32_t reg, uint32_t interlock,
    unsigned __int128 *out) {
  return reemotion_vu0_vector_read_v1(view, reg, interlock, out);
}
STUB_INLINE uint32_t reemotion_stub_vu0_vector_write_v1(
    struct ReEmotionMemoryViewV1 *view, uint32_t reg, uint32_t interlock,
    uint64_t lo, uint64_t hi) {
  return reemotion_vu0_vector_write_v1(view, reg, interlock, lo, hi);
}
STUB_INLINE uint32_t reemotion_stub_vu0_macro_v1(
    struct ReEmotionMemoryViewV1 *view, uint32_t opcode, uint32_t destination,
    uint32_t source, uint32_t target, uint32_t mask) {
  return reemotion_vu0_macro_v1(view, opcode, destination, source, target,
                                mask);
}

#include "ee_bitstream.c"
#include "ee_execution.c"
#include "ee_integer.c"
#include "ee_merge.c"

#include "cop0_stub.c"
#include "iop_stub.c"

#include "syscall_specialized.c"
