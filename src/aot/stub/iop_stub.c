#include "reemotion/runtime/abi_constants.h"
#include <stdint.h>

/* Private offline state, deliberately independent of EE context/Machine ABI.
 * A pending load and a captured branch survive every instruction boundary.
 */
struct ReEmotionIopOfflineState {
  uint32_t gpr[32], pc;
  uint32_t load_reg, load_value, load_pending;
  uint32_t branch_target, branch_pending;
};
#ifdef __cplusplus
static_assert(sizeof(ReEmotionIopOfflineState) ==
              REEMOTION_IOP_OFFLINE_STATE_BYTES);
#else
_Static_assert(sizeof(struct ReEmotionIopOfflineState) ==
                   REEMOTION_IOP_OFFLINE_STATE_BYTES,
               "IOP offline state size");
#endif
extern inline uint32_t reemotion_iop_step_v1(struct ReEmotionIopOfflineState *s,
                                             uint8_t *ram, uint32_t bytes,
                                             uint32_t word, uint32_t pc) {
  const uint32_t rs = (word >> 21) & 31, rt = (word >> 16) & 31;
  const uint32_t rd = (word >> 11) & 31, op = word >> 26, fn = word & 63;
  const uint32_t a = rs ? s->gpr[rs] : 0, b = rt ? s->gpr[rt] : 0;
  const uint32_t immediate = (uint32_t)(int32_t)(int16_t)word;
  const uint32_t sa = (word >> 6) & 31;
  uint32_t dest = rt, value = 0, write = 1, load = 0, address = 0;
  uint32_t branch = 0, target = pc + 8, store = 0;
  if (!op) {
    dest = rd;
    switch (fn) {
    case 0:
      value = b << sa;
      break;
    case 2:
      value = b >> sa;
      break;
    case 3:
      value = sa && (b & 0x80000000) ? (b >> sa) | (~0u << (32 - sa)) : b >> sa;
      break;
    case 8:
    case 9:
      target = a;
      branch = 1;
      dest = rd;
      value = pc + 8;
      write = fn == 9;
      break;
    case 0x21:
      value = a + b;
      break;
    case 0x23:
      value = a - b;
      break;
    case 0x24:
      value = a & b;
      break;
    case 0x25:
      value = a | b;
      break;
    case 0x26:
      value = a ^ b;
      break;
    case 0x2a:
      value = (int32_t)a < (int32_t)b;
      break;
    case 0x2b:
      value = a < b;
      break;
    default:
      return 3;
    }
  } else
    switch (op) {
    case 2:
    case 3:
      branch = 1;
      target = ((pc + 4) & 0xf0000000) | ((word & 0x3ffffff) << 2);
      dest = 31;
      value = pc + 8;
      write = op == 3;
      break;
    case 4:
    case 5:
      branch = 1;
      write = 0;
      if ((a == b) == (op == 4))
        target = pc + 4 + immediate * 4;
      break;
    case 9:
      value = a + immediate;
      break;
    case 12:
      value = a & (word & 0xffff);
      break;
    case 13:
      value = a | (word & 0xffff);
      break;
    case 15:
      value = word << 16;
      break;
    case 35:
    case 43:
      address = a + immediate;
      write = 0;
      if (!ram || (address & 3) || bytes < 4 || address > bytes - 4)
        return 3;
      if (op == 35) {
        for (unsigned j = 0; j < 4; ++j)
          value |= (uint32_t)ram[address + j] << (j * 8);
        load = 1;
      } else
        store = 1;
      break;
    default:
      return 3;
    }
  if (s->load_pending > 1 || s->load_reg > 31 || s->branch_pending > 1 ||
      (branch && s->branch_pending) || (target & 3))
    return 3;
  /* Sources above observe the old load destination. Complete the old load
   * before this instruction's writeback, which wins on register overlap. */
  if (s->load_pending && s->load_reg)
    s->gpr[s->load_reg] = s->load_value;
  s->load_pending = load;
  if (load) {
    s->load_reg = rt;
    s->load_value = value;
  }
  if (store)
    for (unsigned j = 0; j < 4; ++j)
      ram[address + j] = (uint8_t)(b >> (j * 8));
  if (write && dest)
    s->gpr[dest] = value;
  if (s->branch_pending) {
    s->pc = s->branch_target;
    s->branch_pending = 0;
  } else
    s->pc = pc + 4;
  if (branch) {
    s->branch_target = target;
    s->branch_pending = 1;
  }
  s->gpr[0] = 0;
  return 0;
}
#include "iop_execution.h"

extern inline uint32_t reemotion_iop_execute_v1(ReEmotionIopMachineV1 *m,
                                                ReEmotionIopCpuV1 *s,
                                                uint32_t word) {
  return reemotion_iop_execute_word_v1(m, s, word);
}

/* Private compiled bodies validate their binding once at native admission.
 * Successful instruction semantics preserve the load/branch-state invariants.
 */
extern inline uint32_t reemotion_iop_compiled_v1(ReEmotionIopMachineV1 *m,
                                                 ReEmotionIopCpuV1 *s,
                                                 uint32_t word,
                                                 uint32_t cycles) {
  return reemotion_iop_execute_core_v1(m, s, word, 0, cycles);
}

/* IRX fixups are installation-relative, including the carried HI16/LO16
 * pair. Constant relocation kinds disappear during ordinary optimization. */
extern inline uint32_t reemotion_iop_relocated_word_v1(uint32_t base,
                                                       uint32_t word,
                                                       uint32_t kind,
                                                       uint32_t pair) {
  switch (kind) {
  case 2:
    return word + base;
  case 4:
    return (word & 0xfc000000u) |
           (((word & 0x03ffffffu) + (base >> 2)) & 0x03ffffffu);
  case 5: {
    uint32_t value =
        ((word & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)pair + base;
    return (word & 0xffff0000u) | ((value + 0x8000u) >> 16);
  }
  case 6:
    return (word & 0xffff0000u) | ((word + base) & 0xffffu);
  default:
    return word;
  }
}
