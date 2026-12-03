#ifndef REEMOTION_VU_CONTROL_H
#define REEMOTION_VU_CONTROL_H
#include "reemotion/runtime/vu_state.h"

/* VU manual 3.5.3: an E delay pair may compute, but cannot branch,
 * synchronize with an external unit, or access VU Mem. XGKICK requires the VU1
 * Runtime transport. E/M/D/T controls are checked separately. Shared by
 * discovery and the C execution core so neither accepts a broader slot. */
static inline int reemotion_vu_end_slot_lower_supported(uint32_t opcode) {
  return !((opcode >= REEMOTION_VU_B && opcode <= REEMOTION_VU_JALR) ||
           opcode == REEMOTION_VU_LQ || opcode == REEMOTION_VU_SQ ||
           (opcode >= REEMOTION_VU_ILW && opcode <= REEMOTION_VU_SQD) ||
           opcode == REEMOTION_VU_XTOP || opcode == REEMOTION_VU_XITOP ||
           opcode == REEMOTION_VU_XGKICK);
}
#endif
