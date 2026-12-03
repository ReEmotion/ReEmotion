#pragma once
#include "reemotion/support/coroutine/notification.hpp"
#include <atomic>

namespace reemotion::runtime {
namespace detail {
struct ControlAccess;
}

// One execution session. Requests/queries are cross-thread; synchronize all
// callers and finish execution before destruction. paused() acknowledges the
// safe boundary; it does not grant cross-thread access to guest state.
class ExecutionControl {
  friend struct detail::ControlAccess;
  static constexpr unsigned requested = 1, bound = 2, finished = 4, parked = 8;
  // A single atomic word keeps the request and its owner acknowledgement
  // coherent with admission/teardown, without a separate control mutex.
  std::atomic<unsigned> flags_{};
  support::coroutine::Notification notification_;

public:
  void set_paused(bool paused) noexcept;
  bool pause_requested() const noexcept {
    const auto flags = flags_.load(std::memory_order_acquire);
    return (flags & requested) && !(flags & finished);
  }
  bool paused() const noexcept {
    const auto flags = flags_.load(std::memory_order_acquire);
    return (flags & parked) && !(flags & finished);
  }
};
} // namespace reemotion::runtime
