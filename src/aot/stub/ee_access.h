#ifndef REEMOTION_EE_ACCESS_H
#define REEMOTION_EE_ACCESS_H
#include "reemotion/runtime/machine_abi.h"

static inline uint32_t reemotion_cop0_kernel(uint32_t status) {
  return (status & 6) || !(status & 0x18);
}
static inline uint32_t
reemotion_cop0_bank_valid(const struct ReEmotionCop0StateV1 *bank) {
  return bank->layout_id == REEMOTION_COP0_LAYOUT && !bank->reserved[0] &&
         !bank->reserved[1] && !bank->reserved[2] &&
         !(bank->status & ~REEMOTION_COP0_STATUS_MASK) && bank->wired <= 47 &&
         bank->random <= 47 && !bank->reserved2[0] && !bank->reserved2[1] &&
         !bank->reserved2[2];
}
/* Device hints carry no CPU pointer. Inspect CPU masks only at a committed
 * execution boundary; EI can make an already-latched event eligible. */
static inline uint32_t
reemotion_ee_interrupt_ready(const struct ReEmotionMachineV1 *machine) {
  if (!machine->ee_interrupt_pending || !machine->cop0)
    return 0;
  const uint32_t status = machine->cop0->status;
  return (status & (REEMOTION_COP0_EIE | 7)) == (REEMOTION_COP0_EIE | 1) &&
         (status & machine->ee_interrupt_pending &
          REEMOTION_EE_INTERRUPT_LINES);
}
/* Segment eligibility precedes translation; it cannot turn an unmapped address
 * into a backing pointer. Isolated semantic callers without a COP0 binding use
 * the explicit kernel-only baseline. Device/DMA translations do not call this.
 */
static inline uint32_t
reemotion_ee_address_status(const struct ReEmotionMachineV1 *machine,
                            uint64_t address, uint32_t width) {
  const uint32_t a = (uint32_t)address;
  if ((address != (uint64_t)a && address != (uint64_t)(int64_t)(int32_t)a) ||
      !width || (uint64_t)a + width > (UINT64_C(1) << 32))
    return 2;
  const struct ReEmotionCop0StateV1 *bank = machine ? machine->cop0 : 0;
  if (!bank)
    return 0;
  if (!reemotion_cop0_bank_valid(bank))
    return 4;
  const uint32_t status = bank->status;
  if (reemotion_cop0_kernel(status))
    return 0;
  const uint32_t mode = (status >> 3) & 3;
  if (mode == 3)
    return 4;
  if ((uint64_t)a + width <= UINT64_C(0x80000000))
    return 0;
  if (mode == 1 && a >= UINT32_C(0xc0000000) &&
      (uint64_t)a + width <= UINT64_C(0xe0000000))
    return 0;
  return 2;
}
#endif
