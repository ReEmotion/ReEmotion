#include "reemotion/runtime/execution_control.hpp"

namespace reemotion::runtime {
void ExecutionControl::set_paused(bool pause) noexcept {
  auto flags = flags_.load(std::memory_order_acquire);
  do {
    if ((flags & finished) || bool(flags & requested) == pause)
      return;
  } while (!flags_.compare_exchange_weak(
      flags, pause ? flags | requested : flags & ~requested,
      std::memory_order_acq_rel, std::memory_order_acquire));
  notification_.notify();
}
} // namespace reemotion::runtime
