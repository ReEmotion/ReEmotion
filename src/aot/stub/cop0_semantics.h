#ifndef REEMOTION_COP0_SEMANTICS_H
#define REEMOTION_COP0_SEMANTICS_H
#include "ee_access.h"
#include "ee_integer.h"
#include "reemotion/runtime/machine_abi.h"
#include "static_mapping.h"

static inline const struct ReEmotionMappingStepV1 *
reemotion_cop0_mapping_step(struct ReEmotionMachineV1 *machine, uint32_t opcode,
                            uint32_t pc, uint32_t hi) {
  struct ReEmotionMappingStateV1 *s =
      machine->memory ? machine->memory->mapping : 0;
  const struct ReEmotionCop0StateV1 *bank = machine->cop0;
  if (!s || !s->identity || s->reserved || !s->stages ||
      s->stage_count != s->step_count + 1 || s->stage >= s->step_count ||
      !s->steps)
    return 0;
  const struct ReEmotionMappingStepV1 *step = s->steps + s->stage;
  if (step->index >= 48 || step->pc != pc || step->opcode != opcode ||
      step->index != bank->index || step->mask != bank->page_mask ||
      step->hi != hi || step->lo0 != bank->entry_lo0 ||
      step->lo1 != bank->entry_lo1 || step->next_stage != s->stage + 1 ||
      step->next_stage >= s->stage_count)
    return 0;
  return step;
}

/* Decoded operands only. A rejection does not retire or change either bank.
 * Status controls COP usability; capability/binding bits remain owner policy.
 */
static inline uint32_t
reemotion_cop0_effect(struct ReEmotionMachineV1 *machine,
                      struct ReEmotionEeContextV1 *context, uint32_t opcode,
                      uint32_t gpr, uint32_t reg, uint32_t pc) {
  struct ReEmotionCop0StateV1 *bank = machine ? machine->cop0 : 0;
  if (!bank)
    return 3;
  if (!reemotion_cop0_bank_valid(bank))
    return 4;
  const uint32_t status = bank->status;
  if (opcode == 0x0100001a || opcode == 0x01000028) {
    /* EDI, EXL/ERL or kernel permits EI/DI independently of CU0. Otherwise
     * they are successful NOPs; IE and pending interrupt state are untouched.
     */
    if ((status & 0x20000) || reemotion_cop0_kernel(status))
      bank->status = opcode == 0x01000028 ? status | REEMOTION_COP0_EIE
                                          : status & ~REEMOTION_COP0_EIE;
    return 0;
  }
  if (!reemotion_cop0_kernel(status) && !(status & 0x10000000))
    return 2;
  if (opcode == 0x01000015) {
    /* The coherent profile has no resident/dirty cache lines. DXLTG must
     * still overwrite TagLo; writeback/invalidation cannot alter RAM. */
    if (gpr == 0x10) {
      bank->tag_lo = 0;
      return 0;
    }
    if (gpr == 0x14 || gpr == 0x18)
      return 0;
    return 3;
  }
  if (opcode == 0x01000071) {
    const struct ReEmotionMappingStepV1 *step =
        reemotion_cop0_mapping_step(machine, opcode, pc, bank->entry_hi);
    if (!step)
      return 3;
    /* No fallible work remains. Publish the prevalidated stage once, retaining
     * indexed register contents for diagnostics without a per-access TLB scan.
     */
    bank->tlb[step->index][0] = step->mask;
    bank->tlb[step->index][1] = step->hi;
    const uint32_t g = step->lo0 & step->lo1 & 1;
    bank->tlb[step->index][2] = (step->lo0 & ~1u) | g;
    bank->tlb[step->index][3] = (step->lo1 & ~1u) | g;
    machine->memory->mapping->stage = step->next_stage;
    return 0;
  }
  if (opcode == 0x0100003c) {
    uint32_t bits;
    switch (reg) {
    case 0:
      bits = bank->index;
      break;
    case 2:
      bits = bank->entry_lo0;
      break;
    case 3:
      bits = bank->entry_lo1;
      break;
    case 5:
      bits = bank->page_mask;
      break;
    case 10:
      bits = bank->entry_hi;
      break;
    case 6:
      bits = bank->wired;
      break;
    case 12:
      bits = status;
      break;
    case 28:
      bits = bank->tag_lo;
      break;
    default:
      return 3;
    }
    reemotion_scalar_put(context, gpr, reemotion_word_signed(bits));
    return 0;
  }
  if (opcode != 0x01000043)
    return 3;
  const uint32_t bits = (uint32_t)reemotion_scalar_get(context, gpr);
  switch (reg) {
  case 0:
    bank->index = bits & 63;
    return 0;
  case 2:
    bank->entry_lo0 = bits & 0x83ffffff;
    return 0;
  case 3:
    bank->entry_lo1 = bits & 0x03ffffff;
    return 0;
  case 5:
    bank->page_mask = bits & 0x01ffe000;
    return 0;
  case 10: {
    const uint32_t hi = bits & 0xffffe0ff;
    if ((hi ^ bank->entry_hi) & 255) {
      const struct ReEmotionMappingStepV1 *step =
          reemotion_cop0_mapping_step(machine, opcode, pc, hi);
      if (!step)
        return 3;
      machine->memory->mapping->stage = step->next_stage;
    }
    bank->entry_hi = hi;
    return 0;
  }
  case 6:
    if ((bits & 63) > 47)
      return 3; /* Hardware-undefined values cannot acquire invented state. */
    bank->wired = bits & 63;
    bank->random = 47;
    return 0;
  case 28:
    bank->tag_lo = bits;
    return 0;
  case 12: {
    const uint32_t next = bits & REEMOTION_COP0_STATUS_MASK;
    /* Address helpers enforce effective KSU. ERL's alternate kuseg mapping is
     * still unmodeled, so changing ERL remains an effect-free rejection. */
    if ((next & 0x18) == 0x18 || ((next ^ status) & 4))
      return 3;
    bank->status = next;
    context->state_features &=
        ~(REEMOTION_EE_COP1_ACCESS_ENABLED | REEMOTION_EE_COP2_ACCESS_ENABLED);
    if ((next & 0x20000000) &&
        (context->state_features & REEMOTION_EE_COP1_ACCESS_BOUND))
      context->state_features |= REEMOTION_EE_COP1_ACCESS_ENABLED;
    if ((next & 0x40000000) &&
        (context->state_features & REEMOTION_EE_COP2_ACCESS_BOUND))
      context->state_features |= REEMOTION_EE_COP2_ACCESS_ENABLED;
    return 0;
  }
  default:
    return 3;
  }
}
/* BC0 samples devices before entering its slot. Reads are observational and
 * never publish CPU state to the provider. PCR bits0..9 select the condition.
 */
static inline uint32_t reemotion_cop0_condition(
    struct ReEmotionMachineV1 *machine, uint32_t *condition
#ifdef __cplusplus
    ,
    uint32_t (*read)(struct ReEmotionMemoryViewV1 *, uint64_t, uint32_t,
                     unsigned __int128 *)
#endif
) {
#ifndef __cplusplus
#define read reemotion_mmio_read_v1
#endif
  if (!machine || !machine->cop0 || !machine->memory)
    return 3;
#ifdef __cplusplus
  if (!read)
    return 3;
#endif
  if (!reemotion_cop0_bank_valid(machine->cop0))
    return 4;
  const uint32_t status = machine->cop0->status;
  if (!reemotion_cop0_kernel(status) && !(status & 0x10000000))
    return 2;
  unsigned __int128 stat, pcr;
  uint32_t result = read(machine->memory, 0x1000e010, 4, &stat);
  if (!result)
    result = read(machine->memory, 0x1000e020, 4, &pcr);
  if (result)
    return result <= 4 ? result : 4;
  *condition = (((uint32_t)stat | ~(uint32_t)pcr) & 0x3ff) == 0x3ff;
#ifndef __cplusplus
#undef read
#endif
  return 0;
}
#endif
