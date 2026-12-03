#pragma once
#include "ee_interrupt_handlers.hpp"
#include "reemotion/runtime/imports.hpp"
#include "reemotion/support/result.hpp"

namespace reemotion::runtime::detail {
class EeIntcHandlers : public EeInterruptHandlers {
public:
  EeIntcHandlers() : EeInterruptHandlers(0x7fff) {}
  // Result errors are unperformed provider status codes, not guest IDs.
  static Result<std::int32_t, std::uint32_t>
  set_enabled(ReEmotionMemoryViewV1 &, MemoryExports, std::uint32_t cause,
              bool enabled);
};
} // namespace reemotion::runtime::detail
