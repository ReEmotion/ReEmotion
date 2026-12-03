#ifndef REEMOTION_STATIC_MAPPING_H
#define REEMOTION_STATIC_MAPPING_H
#include "reemotion/runtime/mapping_abi.h"
#include "reemotion/runtime/memory_abi.h"
/* All callers check access alignment separately. The complete containing
 * extent must fit one mapping; failed translation never reaches MMIO. */
static inline uint32_t
reemotion_map_address(const struct ReEmotionMappingRangeV1 *ranges,
                      uint32_t count, uint64_t address, uint32_t width,
                      uint32_t access, uint32_t *offset) {
  const uint32_t a = (uint32_t)address;
  if (address != (uint64_t)a && address != (uint64_t)(int64_t)(int32_t)a)
    return 0;
  for (uint32_t i = 0; i < count; ++i) {
    const struct ReEmotionMappingRangeV1 *r = ranges + i;
    if (a >= r->address && a - r->address < r->length &&
        width <= r->length - (a - r->address)) {
      if ((r->flags & access) != access)
        return 0;
      *offset = r->offset + (a - r->address);
      return r->bank;
    }
  }
  return 0;
}
static inline uint32_t
reemotion_view_address(const struct ReEmotionMemoryViewV1 *view,
                       uint64_t address, uint32_t width, uint32_t access,
                       uint32_t *offset) {
  if (!view || view->reserved || view->reserved2 || !view->mapping)
    return 0;
  const struct ReEmotionMappingStateV1 *s = view->mapping;
  if (s->reserved || !s->identity || !s->stages || s->stage >= s->stage_count ||
      s->stage_count != s->step_count + 1 || (s->step_count && !s->steps))
    return 0;
  const struct ReEmotionMappingStageV1 *stage = s->stages + s->stage;
  if (stage->reserved || !stage->ranges || !stage->count)
    return 0;
  return reemotion_map_address(stage->ranges, stage->count, address, width,
                               access, offset);
}
#endif
