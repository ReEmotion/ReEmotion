#ifndef REEMOTION_IOP_ABI_H
#define REEMOTION_IOP_ABI_H
#include "reemotion/runtime/abi_constants.h"
#include <stddef.h>
#include <stdint.h>

typedef struct ReEmotionIopCpuV1 {
  uint32_t gpr[32];
  uint32_t pc, hi, lo, status, cause, epc;
  uint32_t load_reg, load_value, load_pending;
  uint32_t branch_target, branch_pc, branch_pending;
  uint64_t retired;
  uint32_t reserved[2];
} ReEmotionIopCpuV1;

/* All accesses are checked by the execution owner, including MMIO. A nonzero
 * access status means no effect from that access. The callbacks never execute
 * EE/IOP code or retain output pointers. During a native call, callbacks must
 * not mutate its Machine binding fields or CPU register/control state. Those
 * belong exclusively to the native execution owner; memory/device effects and
 * the supplied read output are the callback's mutation boundary. */
typedef struct ReEmotionIopMachineV1 {
  uint32_t layout, bytes;
  void *owner;
  uint32_t (*read)(void *, uint32_t, uint32_t, uint32_t *);
  uint32_t (*write)(void *, uint32_t, uint32_t, uint32_t);
  uint32_t module_base, module_bytes;
  /* Functional IOP cycle credit and independent instruction retirement.
   * Native artifacts must be rebuilt when the compiler's cost policy changes.
   */
  uint64_t remaining, retired;
  uint64_t reserved;
} ReEmotionIopMachineV1;

/* 0=budget exhausted, 1=dispatch, 2=guest exception, 3=unsupported,
 * 4=host failure. Committed work is never rolled back on an exit. */
typedef uint32_t (*ReEmotionIopNativeV1)(ReEmotionIopMachineV1 *,
                                         ReEmotionIopCpuV1 *);
#ifdef __cplusplus
#define REEMOTION_IOP_ASSERT(test) static_assert(test)
#define REEMOTION_IOP_ALIGNOF(type) alignof(type)
#else
#define REEMOTION_IOP_ASSERT(test) _Static_assert(test, #test)
#define REEMOTION_IOP_ALIGNOF(type) _Alignof(type)
#endif
REEMOTION_IOP_ASSERT(sizeof(ReEmotionIopCpuV1) == REEMOTION_IOP_CPU_BYTES);
REEMOTION_IOP_ASSERT(sizeof(ReEmotionIopMachineV1) ==
                     REEMOTION_IOP_MACHINE_BYTES);
REEMOTION_IOP_ASSERT(REEMOTION_IOP_ALIGNOF(ReEmotionIopCpuV1) ==
                     REEMOTION_IOP_CPU_ALIGNMENT);
REEMOTION_IOP_ASSERT(REEMOTION_IOP_ALIGNOF(ReEmotionIopMachineV1) ==
                     REEMOTION_IOP_MACHINE_ALIGNMENT);
#define REEMOTION_IOP_OFFSET(type, field, offset)                              \
  REEMOTION_IOP_ASSERT(offsetof(type, field) == offset)
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, gpr, 0);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, pc, 128);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, hi, 132);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, lo, 136);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, status, 140);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, cause, 144);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, epc, 148);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, load_reg, 152);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, load_value, 156);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, load_pending, 160);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, branch_target, 164);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, branch_pc, 168);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, branch_pending, 172);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, retired, 176);
REEMOTION_IOP_OFFSET(ReEmotionIopCpuV1, reserved, 184);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, layout, 0);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, bytes, 4);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, owner, 8);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, read, 16);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, write, 24);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, module_base, 32);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, module_bytes, 36);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, remaining, 40);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, retired, 48);
REEMOTION_IOP_OFFSET(ReEmotionIopMachineV1, reserved, 56);
#undef REEMOTION_IOP_OFFSET
#undef REEMOTION_IOP_ALIGNOF
#undef REEMOTION_IOP_ASSERT
#endif
