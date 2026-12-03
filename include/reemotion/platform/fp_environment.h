#pragma once
#include <stdint.h>

/* AArch64 FPCR: rounding, flush/default-NaN/alternative-half controls and
 * exception enables. Include newer flush controls so caller state cannot
 * silently change the selected numeric profile. */
#define REEMOTION_ARM_FP_CONTROL_MASK UINT32_C(0x07c89f03)

/* The opaque token preserves both controls and sticky host exception state.
 * It is private host state, never a guest register or container field. */
static inline uint64_t reemotion_host_fp_save(void) {
#if defined(__x86_64__)
  uint32_t control;
  __asm__ volatile("stmxcsr %0" : "=m"(control)::"memory");
  return control;
#elif defined(__aarch64__)
  uint64_t control, status;
  __asm__ volatile("mrs %0, fpcr\n\tmrs %1, fpsr"
                   : "=r"(control), "=r"(status)::"memory");
  return (uint32_t)control | (status << 32);
#else
#error ReEmotion requires an x86_64 or AArch64 floating-point binding
#endif
}

static inline void reemotion_host_fp_restore(uint64_t saved) {
#if defined(__x86_64__)
  const uint32_t control = (uint32_t)saved;
  __asm__ volatile("ldmxcsr %0" ::"m"(control) : "memory");
#elif defined(__aarch64__)
  const uint64_t control = (uint32_t)saved, status = saved >> 32;
  __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, %1" ::"r"(control), "r"(status)
                   : "memory");
#endif
}

/* Profile2/VU uses nearest; COP1 profiles1/3 use toward-zero. Raw transfers
 * do not use this scope. No host exception flags escape guest arithmetic. */
static inline uint64_t reemotion_host_fp_enter(uint32_t profile) {
  const uint64_t saved = reemotion_host_fp_save();
#if defined(__x86_64__)
  reemotion_host_fp_restore(((uint32_t)saved & ~UINT32_C(0xe07f)) |
                            UINT32_C(0x1f80) |
                            (profile == 2 ? 0 : UINT32_C(0x6000)));
#elif defined(__aarch64__)
  reemotion_host_fp_restore(((uint32_t)saved & ~REEMOTION_ARM_FP_CONTROL_MASK) |
                            (profile == 2 ? 0 : UINT32_C(0xc00000)));
#endif
  return saved;
}

#ifdef __cplusplus
namespace reemotion::platform {
// Thread-local hardware state is restored on every scope exit, including
// errors. The scope cannot be copied or transferred to another execution owner.
class FloatingEnvironment {
  uint64_t saved_;

public:
  explicit FloatingEnvironment(uint32_t profile = 2)
      : saved_(reemotion_host_fp_enter(profile)) {}
  ~FloatingEnvironment() { reemotion_host_fp_restore(saved_); }
  FloatingEnvironment(const FloatingEnvironment &) = delete;
  FloatingEnvironment &operator=(const FloatingEnvironment &) = delete;
};
} // namespace reemotion::platform
#endif
