#ifndef REEMOTION_PS2_IOP_CYCLES_H
#define REEMOTION_PS2_IOP_CYCLES_H
#include <stdint.h>

/* Functional PS2 IOP timing: the ordinary cycle plus PCSX2's recompiler
 * penalties (7 for MULT/MULTU, 40 for DIV/DIVU). This is not a pipelined,
 * hardware-cycle-accurate model. Keep native and interpreted charging shared.
 */
static inline uint32_t reemotion_iop_instruction_cycles_v1(uint32_t word) {
  if ((word >> 26) == 0) {
    const uint32_t fn = word & 63;
    if (fn == 24 || fn == 25)
      return 8;
    if (fn == 26 || fn == 27)
      return 41;
  }
  return 1;
}
#endif
