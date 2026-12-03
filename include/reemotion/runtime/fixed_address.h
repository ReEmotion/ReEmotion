#ifndef REEMOTION_FIXED_ADDRESS_H
#define REEMOTION_FIXED_ADDRESS_H
#include "reemotion/runtime/memory_abi.h"
/* Pure fixed-memory-v1 translation shared by native helpers and IR execution.
 * 0 unmapped; 1 RAM; 2 scratchpad; 3 MMIO; 4 VU0 MicroMem; 5 DataMem. Output is
 * a backing/physical offset.
 */
static inline uint32_t
reemotion_fixed_address_v0(uint64_t address, uint32_t width, uint32_t *offset) {
  const uint32_t a = (uint32_t)address;
  /* Accept zero/sign-extended B32 addresses, not arbitrary truncated B64
   * values. */
  if (address != (uint64_t)a && address != (uint64_t)(int64_t)(int32_t)a)
    return 0;
  const uint32_t region = a & 0xfe000000u;
  if (region == 0 || region == 0x20000000u || region == 0x30000000u ||
      region == 0x80000000u || region == 0xa0000000u) {
    *offset = a & 0x01ffffffu;
    return width <= REEMOTION_STUB_RAM_BYTES - *offset ? REEMOTION_STUB_RAM : 0;
  }
  if (a >= 0x70000000u && a < 0x70004000u) {
    *offset = a - 0x70000000u;
    return width <= REEMOTION_STUB_SPR_BYTES - *offset ? REEMOTION_STUB_SPR : 0;
  }
  if (a < 0x20000000u || (a & 0xc0000000u) == 0x80000000u) {
    /* Normalize only declared physical/KSEG views. Each window checks its full
     * access extent; the gaps between VU banks are not additional MMIO mirrors.
     */
    const uint32_t physical = a & 0x1fffffffu;
    if (physical >= 0x11000000u && physical < 0x11001000u) {
      *offset = physical - 0x11000000u;
      return width <= 4096u - *offset ? REEMOTION_STUB_VU_MICRO : 0;
    }
    if (physical >= 0x11004000u && physical < 0x11005000u) {
      *offset = physical - 0x11004000u;
      return width <= 4096u - *offset ? REEMOTION_STUB_VU_DATA : 0;
    }
    if ((physical >= 0x10000000u && physical < 0x10010000u &&
         width <= 0x10010000u - physical) ||
        (physical >= 0x12000000u && physical < 0x12002000u &&
         width <= 0x12002000u - physical) ||
        (physical >= 0x11008000u && physical < 0x11010000u &&
         width <= 0x4000u - (physical & 0x3fffu))) {
      *offset = physical;
      return 3;
    }
  }
  return 0;
}
#endif
