#include "reemotion/runtime/vu0_abi.h"
/* Standalone stub/ABI test providers. Product services belong to serial
 * Runtime. */
extern "C" uint32_t reemotion_vu0_macro_v1(ReEmotionMemoryViewV1 *, uint32_t,
                                           uint32_t, uint32_t, uint32_t,
                                           uint32_t) {
  return 3;
}
extern "C" uint32_t reemotion_vu0_start_v1(ReEmotionMemoryViewV1 *, uint32_t,
                                           ReEmotionVuReplyV1 *) {
  return 3;
}
extern "C" uint32_t reemotion_vu0_control_read_v1(ReEmotionMemoryViewV1 *,
                                                  uint32_t, uint32_t,
                                                  uint32_t *) {
  return 3;
}
extern "C" uint32_t reemotion_vu0_control_write_v1(ReEmotionMemoryViewV1 *,
                                                   uint32_t, uint32_t,
                                                   uint32_t) {
  return 3;
}
extern "C" uint32_t reemotion_vu0_vector_read_v1(ReEmotionMemoryViewV1 *,
                                                 uint32_t, uint32_t,
                                                 unsigned __int128 *) {
  return 3;
}
extern "C" uint32_t reemotion_vu0_vector_write_v1(ReEmotionMemoryViewV1 *,
                                                  uint32_t, uint32_t, uint64_t,
                                                  uint64_t) {
  return 3;
}
