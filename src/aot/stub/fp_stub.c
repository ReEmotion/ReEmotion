/* Scalar declarations are bound to the selected host's intrinsics after the
 * portable seed is loaded. Numeric policy stays in C, not in the binder. */
uint64_t reemotion_stub_fp_save_v1(void);
void reemotion_stub_fp_restore_v1(uint64_t);
uint32_t reemotion_stub_fp_arch_v1(void);

extern inline uint64_t reemotion_cop1_env_enter_v1(uint32_t profile) {
  const uint64_t saved = reemotion_stub_fp_save_v1();
  const uint32_t aarch64 = reemotion_stub_fp_arch_v1();
  const uint64_t mask = aarch64 ? UINT64_C(0x07c89f03) : UINT64_C(0xe07f);
  const uint64_t rounding = profile == 2 ? 0 : aarch64 ? 0xc00000 : 0x6000;
  /* The high token half holds AArch64 FPSR; clear temporary flags, but retain
   * them in saved so leave restores the caller's complete environment. */
  reemotion_stub_fp_restore_v1(((uint32_t)saved & ~mask) |
                               (aarch64 ? 0 : 0x1f80) | rounding);
  return saved;
}

extern inline void reemotion_cop1_env_leave_v1(uint64_t saved) {
  reemotion_stub_fp_restore_v1(saved);
}
