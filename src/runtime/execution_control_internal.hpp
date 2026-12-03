#pragma once
#include "reemotion/runtime/execution_control.hpp"

namespace reemotion::runtime::detail {
struct ControlAccess {
  static bool bind(ExecutionControl &c) {
    return !(c.flags_.fetch_or(c.bound, std::memory_order_acq_rel) & c.bound);
  }
  static void finish(ExecutionControl &c) {
    c.flags_.fetch_or(c.finished, std::memory_order_acq_rel);
    c.notification_.notify();
  }
  static bool finished(ExecutionControl &c) {
    return c.flags_.load(std::memory_order_acquire) & c.finished;
  }
  static bool publish(ExecutionControl &c, bool paused) {
    auto flags = c.flags_.load(std::memory_order_acquire);
    do {
      if ((flags & c.finished) || bool(flags & c.requested) != paused)
        return false;
    } while (!c.flags_.compare_exchange_weak(
        flags, paused ? flags | c.parked : flags & ~c.parked,
        std::memory_order_acq_rel, std::memory_order_acquire));
    return true;
  }
  static support::coroutine::Notification &notice(ExecutionControl &c) {
    return c.notification_;
  }
};
struct ControlSession {
  ExecutionControl *control;
  bool bound;
  explicit ControlSession(ExecutionControl *c)
      : control(c), bound(!c || ControlAccess::bind(*c)) {}
  ~ControlSession() {
    if (control && bound)
      ControlAccess::finish(*control);
  }
};
} // namespace reemotion::runtime::detail
