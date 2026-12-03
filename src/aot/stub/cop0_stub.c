#include "cop0_semantics.h"
extern inline uint32_t reemotion_stub_bc0_v1(struct ReEmotionMachineV1 *machine,
                                             uint32_t *condition) {
  return reemotion_cop0_condition(machine, condition);
}
extern inline uint32_t
reemotion_stub_cop0_v1(struct ReEmotionMachineV1 *machine,
                       struct ReEmotionEeContextV1 *context, uint32_t opcode,
                       uint32_t gpr, uint32_t reg, uint32_t pc) {
  return reemotion_cop0_effect(machine, context, opcode, gpr, reg, pc);
}
