#pragma once
#include "ee_interrupt_handlers.hpp"
#include "reemotion/runtime/imports.hpp"
#include "reemotion/support/result.hpp"

namespace reemotion::runtime::detail {
class EeDmacHandlers : public EeInterruptHandlers {
public:
  // Channel completion0..9, stall13, MFIFO14 and bus error15. Reserved
  // causes10..12 never become handler queues or mask bits.
  EeDmacHandlers() : EeInterruptHandlers(0xe3ff) {}
  static Result<std::int32_t, std::uint32_t>
  set_enabled(ReEmotionMemoryViewV1 &, MemoryExports, std::uint32_t cause,
              bool enabled);
};
} // namespace reemotion::runtime::detail
