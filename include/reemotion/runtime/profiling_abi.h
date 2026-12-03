#ifndef REEMOTION_PROFILING_ABI_H
#define REEMOTION_PROFILING_ABI_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum ReEmotionProfileKindV1 {
  REEMOTION_PROFILE_EE_REGION = 1,
  REEMOTION_PROFILE_IOP_REGION = 2,
  REEMOTION_PROFILE_MMIO_READ = 3,
  REEMOTION_PROFILE_MMIO_WRITE = 4,
  REEMOTION_PROFILE_CLOCK = 5,
  REEMOTION_PROFILE_INTERRUPT = 6,
  REEMOTION_PROFILE_HLE = 7,
  REEMOTION_PROFILE_VU0 = 8,
  /* Count-only access attempts: width occupies bits16..31 of kind. */
  REEMOTION_PROFILE_MEMORY_READ = 9,
  REEMOTION_PROFILE_MEMORY_WRITE = 10,
  /* One instantaneous timestamp marking arrival at a selected guest block.
   * identity is the module ID; site is its guest PC, not a region ID. */
  REEMOTION_PROFILE_EE_POINT = 11
};
/* Optional host timestamp instrumentation imports. Every active begin/end
 * appends a raw point; there is no sparse duration sampling or duration sum. No
 * guest CPU/memory pointer crosses this interface. Tokens belong to the current
 * execution-owner session. The kind selects the identity domain: module
 * ID/region site for native regions; full 64-bit guest address/site0 for MMIO;
 * identity0/site0 otherwise. EE_POINT appends one instantaneous point and
 * returns zero, without allocating a span or requiring an end call. */
uint64_t reemotion_profile_begin_v1(uint32_t kind, uint64_t identity,
                                    uint32_t site);
void reemotion_profile_end_v1(uint64_t token);
#ifdef __cplusplus
}
#endif
#endif
