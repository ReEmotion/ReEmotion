#include "reemotion/platform/fp_environment.h"
uint64_t reemotion_stub_fp_save_v1(void) { return reemotion_host_fp_save(); }
void reemotion_stub_fp_restore_v1(uint64_t saved) {
  reemotion_host_fp_restore(saved);
}
uint32_t reemotion_stub_fp_arch_v1(void) {
#if defined(__aarch64__)
  return 1;
#else
  return 0;
#endif
}
