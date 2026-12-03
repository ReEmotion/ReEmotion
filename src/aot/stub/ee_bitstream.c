/* Private semantic fusion of a complete, compiler-proven byte-reservoir
 * routine. All failures before work decline without guest effects. At a real
 * quota/IRQ boundary publish the exact logical block and resume the original
 * CFG; never run cached values through an external observer. */
struct ReEmotionBitstreamWork {
  struct ReEmotionEeContextV1 *cpu, *shared;
  struct ReEmotionMachineV1 *machine;
  const uint64_t *descriptor;
  uint32_t (*quota)(struct ReEmotionMachineV1 *, struct ReEmotionEeContextV1 *,
                    struct ReEmotionEeContextV1 *, uint64_t, uint32_t, uint32_t,
                    uint32_t, uint32_t, uint64_t);
  uint8_t *ram;
  uint64_t r[9], window, total;
  uint64_t end;
  uint32_t object, pointer, count, start, dirty;
};
static inline uint32_t reemotion_stub_bitstream_read32(const uint8_t *p) {
  uint32_t v;
  __builtin_memcpy(&v, p, 4);
  return v;
}
static inline uint64_t reemotion_stub_bitstream_read64(const uint8_t *p) {
  uint64_t v;
  __builtin_memcpy(&v, p, 8);
  return v;
}
static inline uint64_t reemotion_stub_bitstream_sext32(uint32_t v) {
  return ((uint64_t)v ^ UINT64_C(0x80000000)) - UINT64_C(0x80000000);
}
static inline void
reemotion_stub_bitstream_publish(struct ReEmotionBitstreamWork *w) {
  uint8_t *p = w->ram + w->object;
  if (w->dirty & 1)
    __builtin_memcpy(p, &w->window, 8);
  if (w->dirty & 2)
    __builtin_memcpy(p + 16, &w->count, 4);
  if (w->dirty & 4)
    __builtin_memcpy(p + 12, &w->pointer, 4);
  if (w->dirty & 8)
    __builtin_memcpy(p + 24, &w->total, 8);
  for (uint32_t n = 0; n < 9; ++n)
    w->cpu->gpr[n + 2] =
        (w->cpu->gpr[n + 2] & ~((ReEmotionB128)UINT64_MAX)) | w->r[n];
}
static inline uint32_t
reemotion_stub_bitstream_step(struct ReEmotionBitstreamWork *w, uint32_t block,
                              uint32_t next, uint32_t returning) {
  struct ReEmotionMachineV1 *m = w->machine;
  const uint64_t cost = w->descriptor[block], previous = m->ee_cost_fp8;
  const uint32_t callbacks = (uint32_t)w->descriptor[10];
  if (cost <= UINT64_MAX - previous &&
      previous + cost < m->ee_next_boundary_fp8 &&
      (!callbacks || returning || !reemotion_ee_interrupt_ready(m))) {
    m->ee_cost_fp8 = previous + cost;
    return 0;
  }
  reemotion_stub_bitstream_publish(w);
  const uint64_t target = returning ? (uint64_t)w->cpu->gpr[31] : 0;
  const uint32_t pc =
      returning ? (uint32_t)target : (uint32_t)w->descriptor[9] + next;
  const uint32_t status =
      w->quota(m, w->cpu, w->shared, cost, 1, pc, returning ? 6 : 0, 0, target);
  if (status)
    return (status << 8) | 3;
  return returning ? 1 : ((next + 1) << 8) | 2;
}
STUB_INLINE uint32_t reemotion_stub_bitstream_refill_v1(
    struct ReEmotionEeContextV1 *cpu, struct ReEmotionMachineV1 *machine,
    struct ReEmotionEeContextV1 *shared, const uint64_t *descriptor,
    uint32_t continuation,
    uint32_t (*quota)(struct ReEmotionMachineV1 *,
                      struct ReEmotionEeContextV1 *,
                      struct ReEmotionEeContextV1 *, uint64_t, uint32_t,
                      uint32_t, uint32_t, uint32_t, uint64_t)) {
  if (!cpu || !shared || !machine || !descriptor || !quota ||
      continuation > 1 || !(cpu->state_features & 1) ||
      reemotion_stub_low_ram_admitted_v1(machine))
    return 0;
  const struct ReEmotionEeCodeStateV1 *code = machine->code;
  if (code && !code->dirty)
    return 0;
  struct ReEmotionMemoryViewV1 *view = machine->memory;
  if (!view || !view->ram || view->reserved ||
      (view->protected_count && !view->protected_ranges))
    return 0;
  if (!code || *code->dirty || code->manual) {
    // The EE owner may be in manual source-validation mode. Check the WHOLE
    // idiom once, then prove our writes disjoint from it. A real observer ends
    // the helper; no validity is cached across callbacks or future entries.
    uint64_t different = 0;
    for (uint32_t n = 0; n < 19; ++n)
      different |=
          reemotion_stub_bitstream_read64(view->ram + descriptor[8] + n * 8) ^
          descriptor[11 + n];
    if (different)
      return 0;
  }
  const uint64_t object = (uint64_t)cpu->gpr[continuation ? 6 : 4];
  if (object > REEMOTION_STUB_RAM_BYTES - 40 || (object & 7) ||
      (object < descriptor[8] + 152 && descriptor[8] < object + 40))
    return 0;
  struct ReEmotionBitstreamWork w;
  w.cpu = cpu;
  w.shared = shared;
  w.machine = machine;
  w.descriptor = descriptor;
  w.quota = quota;
  w.ram = view->ram;
  w.object = (uint32_t)object;
  w.dirty = 0;
  for (uint32_t n = 0; n < 9; ++n)
    w.r[n] = (uint64_t)cpu->gpr[n + 2];
  const uint8_t *p = w.ram + object;
  w.window = reemotion_stub_bitstream_read64(p);
  w.count = reemotion_stub_bitstream_read32(p + 16);
  w.pointer = reemotion_stub_bitstream_read32(p + 12);
  w.start = reemotion_stub_bitstream_read32(p + 32);
  const uint64_t end = continuation
                           ? w.r[6]
                           : reemotion_stub_bitstream_sext32(
                                 reemotion_stub_bitstream_read32(p + 36));
  const uint32_t count = continuation ? w.count : w.count - (uint32_t)w.r[3];
  if (continuation && count >= 57)
    return 0;
  const uint32_t bytes = count < 57 ? (64 - count) / 8 : 0;
  if (bytes) {
    if (end <= REEMOTION_STUB_RAM_BYTES) {
      if (w.start >= end || w.pointer < w.start || w.pointer >= end ||
          (w.start < object + 40 && object < end))
        return 0;
    } else {
      // A sign-extended LW end of -1 denotes the common linear reservoir.
      // It is only a comparison value, not an address that is dereferenced.
      // Prove the actual <=8-byte read footprint and preserve full B64 t0.
      if (w.pointer > REEMOTION_STUB_RAM_BYTES - bytes ||
          (w.pointer < object + 40 && object < w.pointer + bytes))
        return 0;
    }
  }
  w.end = end;
  const uint32_t wraps = bytes && end <= REEMOTION_STUB_RAM_BYTES
                             ? (w.pointer - w.start + bytes) / (w.end - w.start)
                             : 0;
  const uint64_t complete_cost =
      bytes ? (continuation ? 0 : descriptor[0] + descriptor[1]) +
                  bytes * (descriptor[2] + descriptor[4]) +
                  wraps * descriptor[3] + descriptor[5] + descriptor[7]
            : descriptor[0] + descriptor[6] + descriptor[7];
  const uint64_t previous = machine->ee_cost_fp8;
  // With no observer/IRQ before the final block, RAM and GPR working values
  // need not be repeatedly spilled through the per-block continuation helper.
  // Every original cost still contributes exactly once. A near boundary uses
  // the literal-block path below and its precise partial continuation.
  if (complete_cost <= UINT64_MAX - previous &&
      previous + complete_cost < machine->ee_next_boundary_fp8 &&
      (!descriptor[10] || !reemotion_ee_interrupt_ready(machine))) {
    if (!continuation) {
      w.r[4] = object;
      w.window <<= w.r[3] & 63;
      w.count = count;
      w.r[1] = reemotion_stub_bitstream_sext32(count);
      w.r[2] = count < 57;
      w.r[7] = w.r[3];
      w.r[8] = reemotion_stub_bitstream_read64(p + 24);
      w.dirty = 3;
      if (bytes)
        w.r[6] = w.end;
    }
    for (uint32_t n = 0; n < bytes; ++n) {
      w.window |= (uint64_t)w.ram[w.pointer] << (56 - w.count);
      w.r[3] = (uint64_t)w.pointer + 1;
      w.r[5] = w.count;
      w.count += 8;
      w.pointer = w.r[3] < w.r[6] ? (uint32_t)w.r[3] : w.start;
    }
    if (bytes) {
      w.r[2] = w.window;
      w.r[1] = 0;
      w.dirty |= 7;
    }
    w.r[0] = w.r[8] + w.r[7];
    w.total = w.r[0];
    w.dirty |= 8;
    machine->ee_cost_fp8 = previous + complete_cost;
    reemotion_stub_bitstream_publish(&w);
    return 1;
  }
  uint32_t status;
  if (!continuation) {
    w.r[4] = object;
    w.window <<= w.r[3] & 63;
    w.count = count;
    w.r[0] = w.window;
    w.r[1] = reemotion_stub_bitstream_sext32(count);
    w.r[2] = count < 57;
    w.dirty |= 3;
    status = reemotion_stub_bitstream_step(&w, 0, count < 57 ? 36 : 132, 0);
    if (status)
      return status;
    w.r[7] = w.r[3];
    w.r[8] = reemotion_stub_bitstream_read64(p + 24);
    if (count >= 57) {
      w.r[0] = w.r[8] + w.r[7];
      status = reemotion_stub_bitstream_step(&w, 6, 144, 0);
      if (status)
        return status;
    } else {
      w.r[6] = w.end;
      status = reemotion_stub_bitstream_step(&w, 1, 48, 0);
      if (status)
        return status;
    }
  }
  if (count < 57) {
    do {
      w.r[3] = (uint64_t)w.pointer + 1;
      w.r[5] = w.count;
      w.r[1] = (uint64_t)w.ram[w.pointer] << (56 - w.count);
      w.window |= w.r[1];
      w.r[2] = w.window;
      w.r[0] = w.r[3] < w.r[6];
      w.pointer = (uint32_t)w.r[3];
      w.dirty |= 5;
      status = reemotion_stub_bitstream_step(&w, 2, w.r[0] ? 108 : 100, 0);
      if (status)
        return status;
      if (!w.r[0]) {
        w.pointer = w.start;
        w.r[0] = w.start;
        status = reemotion_stub_bitstream_step(&w, 3, 108, 0);
        if (status)
          return status;
      }
      w.count += 8;
      w.r[0] = w.count;
      w.r[1] = w.count < 57;
      w.dirty |= 2;
      status = reemotion_stub_bitstream_step(&w, 4, w.r[1] ? 48 : 124, 0);
      if (status)
        return status;
    } while (w.r[1]);
    w.r[0] = w.r[8] + w.r[7];
    status = reemotion_stub_bitstream_step(&w, 5, 144, 0);
    if (status)
      return status;
  }
  w.total = w.r[0];
  w.dirty |= 8;
  status = reemotion_stub_bitstream_step(&w, 7, 0, 1);
  if (status)
    return status;
  reemotion_stub_bitstream_publish(&w);
  return 1;
}
