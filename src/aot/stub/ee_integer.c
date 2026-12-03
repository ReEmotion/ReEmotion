#include "ee_mmi.h"
extern inline uint32_t
reemotion_stub_integer_v1(struct ReEmotionEeContextV1 *context, uint32_t opcode,
                          uint32_t destination, uint32_t source,
                          uint32_t target, uint64_t immediate) {
  switch (opcode) {
#define EE_MMI(name, id, encoding, mask, select, schema, effects, cost) case id:
#include "reemotion/ps2/ee_mmi.def"
#undef EE_MMI
    return reemotion_mmi_effect(context, opcode, destination, source, target,
                                immediate);
  default:
    break;
  }
  return reemotion_integer_effect(context, opcode, destination, source, target,
                                  immediate);
}
