/* Unaligned merge operations commit only selected bytes. Partial MMIO has no
 * byte-enable contract, so it must never become a widened device access. */
extern inline uint32_t reemotion_stub_merge_static_v1(
    struct ReEmotionMemoryViewV1 *view,
    const struct ReEmotionMappingRangeV1 *ranges, uint32_t count,
    struct ReEmotionEeContextV1 *context, uint32_t width, uint32_t left,
    uint32_t load, uint32_t destination, uint64_t address) {
  const uint32_t lane_offset = address & (width - 1);
  const uint64_t aligned = address & ~(uint64_t)(width - 1);
  const uint32_t first = left ? 0 : lane_offset;
  const uint32_t end = left ? lane_offset + 1 : width;
  uint32_t offset = 0;
  const uint32_t bank = reemotion_map_address(ranges, count, aligned, width,
                                              load ? 4 : 2, &offset);
  if (!bank)
    return 2;
  if (!view || view->reserved)
    return 4;
  ReEmotionB128 raw = 0;
  const uint64_t previous = reemotion_scalar_get(context, destination);
  if (!load)
    for (uint32_t k = first; k < end; ++k) {
      const uint32_t lane =
          left ? width - 1 - lane_offset + k : k - lane_offset;
      raw |= (ReEmotionB128)(uint8_t)(previous >> (8 * lane)) << (8 * k);
    }
  if (bank == 3) {
    if (first != 0 || end != width)
      return 3;
    const uint32_t status =
        load ? reemotion_stub_read_static_v1(view, ranges, count, aligned,
                                             width, &raw)
             : reemotion_stub_write_static_v1(view, ranges, count, aligned,
                                              width, (uint64_t)raw, 0);
    if (status)
      return status;
  } else {
    uint8_t *backing = bank == REEMOTION_STUB_RAM        ? view->ram
                       : bank == REEMOTION_STUB_SPR      ? view->scratchpad
                       : bank == REEMOTION_STUB_VU_MICRO ? view->vu0_micro
                                                         : view->vu0_data;
    if (!backing || (!load && view->protected_count && !view->protected_ranges))
      return 4;
    if (!load) {
      /* Validate every selected byte before the first write, including aliases
       * and identical-value stores into protected instruction storage. */
      for (uint32_t i = 0; i < view->protected_count; ++i) {
        const struct ReEmotionProtectedRangeV0 *range =
            &view->protected_ranges[i];
        if (range->bank != bank)
          continue;
        for (uint32_t k = first; k < end; ++k)
          if (offset + k >= range->begin && offset + k < range->end)
            __builtin_trap();
      }
      for (uint32_t k = first; k < end; ++k)
        backing[offset + k] = (uint8_t)(raw >> (8 * k));
    } else
      for (uint32_t k = first; k < end; ++k)
        raw |= (ReEmotionB128)backing[offset + k] << (8 * k);
  }
  if (load) {
    uint64_t result = previous;
    for (uint32_t k = first; k < end; ++k) {
      const uint32_t lane =
          left ? width - 1 - lane_offset + k : k - lane_offset;
      result = (result & ~(UINT64_C(255) << (8 * lane))) |
               ((uint64_t)(uint8_t)(raw >> (8 * k)) << (8 * lane));
    }
    if (width == 4)
      result = reemotion_word_signed((uint32_t)result);
    reemotion_scalar_put(context, destination, result);
  }
  return 0;
}
extern inline uint32_t
reemotion_stub_merge_v1(struct ReEmotionMemoryViewV1 *v,
                        struct ReEmotionEeContextV1 *context, uint32_t width,
                        uint32_t left, uint32_t load, uint32_t destination,
                        uint64_t address) {
  if (!v || !v->mapping || v->mapping->stage >= v->mapping->stage_count)
    return 4;
  const struct ReEmotionMappingStageV1 *s =
      v->mapping->stages + v->mapping->stage;
  return reemotion_stub_merge_static_v1(v, s->ranges, s->count, context, width,
                                        left, load, destination, address);
}
extern inline uint32_t reemotion_stub_guest_merge_static_v1(
    struct ReEmotionMachineV1 *machine,
    const struct ReEmotionMappingRangeV1 *ranges, uint32_t count,
    struct ReEmotionEeContextV1 *context, uint32_t width, uint32_t left,
    uint32_t load, uint32_t destination, uint64_t address) {
  if (!machine)
    return 4;
  if (width != 4 && width != 8)
    return 3;
  const uint32_t status = reemotion_ee_address_status(
      machine, address & ~(uint64_t)(width - 1), width);
  return status ? status
                : reemotion_stub_merge_static_v1(machine->memory, ranges, count,
                                                 context, width, left, load,
                                                 destination, address);
}
