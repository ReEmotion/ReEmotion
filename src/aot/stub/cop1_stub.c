#pragma STDC FENV_ACCESS ON
#pragma STDC FP_CONTRACT OFF
#include "cop1_stub.h"
/* Each wrapper scopes host FP controls around the same numeric core used by
 * the interpreter. Ordinary inline keeps specialization available to LLVM
 * without forcing every arithmetic helper into every caller. */
#define COP1_HELPER(name, profile)                                             \
  extern inline void name(struct ReEmotionCop1ResultV1 *out, uint32_t opcode,  \
                          uint32_t fs, uint32_t ft, uint32_t acc) {            \
    const uint64_t saved = reemotion_cop1_env_enter_v1(profile);               \
    cop1_numeric(out, opcode, fs, ft, acc, profile);                           \
    reemotion_cop1_env_leave_v1(saved);                                        \
  }
COP1_HELPER(reemotion_cop1_compatible_v1, 1)
/* These are selected numeric policies, not different COP1 encodings. Raw
 * moves bypass arithmetic normalization inside the shared numeric core. */
COP1_HELPER(reemotion_cop1_fast_v1, 2)
COP1_HELPER(reemotion_cop1_accurate_v1, 3)
