#ifndef REEMOTION_KERNEL_DISPATCH_H
#define REEMOTION_KERNEL_DISPATCH_H
#include "cop0_semantics.h"

/* Private to the synchronous uploaded-kernel executor. EPC is deliberately not
 * added to the public COP0 bank: ordinary application ERET remains unsupported.
 * phase: 0 kernel, 1 user trampoline, 2 callback returned, awaiting syscall -8.
 */
struct ReEmotionKernelDispatch {
  uint32_t epc, epc_valid, phase;
};

static inline uint32_t reemotion_kernel_trampoline_opcode(uint32_t phase,
                                                          uint32_t opcode) {
  /* The admitted SDK user trampoline only constructs SP, calls the application
   * and resumes. Memory and privileged user instructions belong to the real
   * application executor, never this Machine-free kernel interpreter. */
  return !phase || opcode == 0x01000035 || opcode == 0x01000003 ||
         opcode == 0x01000055 || opcode == 0x0100006a ||
         (phase == 1 && opcode == 0x0100002b);
}

static inline uint32_t
reemotion_kernel_control(struct ReEmotionMachineV1 *machine,
                         struct ReEmotionEeContextV1 *cpu,
                         struct ReEmotionKernelDispatch *dispatch,
                         uint32_t opcode, uint32_t gpr, uint32_t reg) {
  if (cpu->control_flags || cpu->pending_operation || dispatch->phase)
    return 3;
  struct ReEmotionCop0StateV1 *bank = machine->cop0;
  if (opcode == 0x01000082) { /* ERET, no delay slot. */
    if (!dispatch->epc_valid || !(bank->status & 2) || (bank->status & 4) ||
        (bank->status & 0x18) != 0x10 || (dispatch->epc & 3) ||
        dispatch->epc >= UINT32_C(0x80000000))
      return 3;
    bank->status &= ~2u;
    cpu->pc = dispatch->epc;
    dispatch->epc_valid = 0;
    dispatch->phase = 1;
    return 0;
  }
  if ((opcode == 0x0100003c || opcode == 0x01000043) && reg == 14) {
    if (!reemotion_cop0_kernel(bank->status))
      return 3;
    if (opcode == 0x01000043) {
      const uint64_t target = reemotion_scalar_get(cpu, gpr);
      if (target > UINT32_MAX || (target & 3))
        return 3;
      dispatch->epc = (uint32_t)target;
      dispatch->epc_valid = 1;
    } else {
      if (!dispatch->epc_valid)
        return 3;
      reemotion_scalar_put(cpu, gpr, reemotion_word_signed(dispatch->epc));
    }
  } else {
    if (opcode != 0x0100001a && opcode != 0x01000028 &&
        !((opcode == 0x0100003c || opcode == 0x01000043) && reg == 12))
      return 3;
    const uint32_t status =
        reemotion_cop0_effect(machine, cpu, opcode, gpr, reg, cpu->pc);
    if (status)
      return status;
  }
  cpu->pc += 4;
  return 0;
}

static inline uint32_t
reemotion_kernel_resume(struct ReEmotionMachineV1 *machine,
                        struct ReEmotionEeContextV1 *cpu,
                        struct ReEmotionKernelDispatch *dispatch,
                        uint32_t code20, uint32_t resume_pc) {
  if (dispatch->phase != 2 || cpu->control_flags || cpu->pending_operation ||
      code20 || reemotion_scalar_get(cpu, 3) != UINT64_C(0xfffffffffffffff8) ||
      (machine->cop0->status & 0x1e) != 0x10 || !resume_pc || (resume_pc & 3))
    return 3;
  /* Execute the installed ResumeIntrDispatch bytes, including restored RA/SP.
   * This synthetic kernel entry is not a completed application HLE service. */
  machine->cop0->status |= 2;
  cpu->pc = resume_pc;
  dispatch->phase = 0;
  return 0;
}
#endif
