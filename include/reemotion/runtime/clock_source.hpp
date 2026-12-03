#pragma once

#include "reemotion/support/result.hpp"
#include <cstdint>
#include <memory>

namespace reemotion::runtime {
enum class ClockWaitResult { ready, cancelled, failed };

// Borrowed monotonic nanosecond backend. Cancellation alone is cross-thread
// callable; synchronize callers before destroying the source/backend owner.
struct ClockSourceHost {
  void *opaque{};
  std::uint64_t (*now)(void *){};
  ClockWaitResult (*wait_until)(void *, std::uint64_t){};
  void (*cancel)(void *){};
};

// Shared time base, independent of EE/IOP execution accounting. Reading host
// time never retires guest work or advances a device. The default Linux backend
// uses CLOCK_MONOTONIC and cancelable absolute waits; coroutine owners use
// now() to calculate Scheduler::sleep durations instead of blocking
// wait_until().
class ClockSource {
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit ClockSource(std::unique_ptr<Impl>);

public:
  ~ClockSource();
  ClockSource(const ClockSource &) = delete;
  ClockSource &operator=(const ClockSource &) = delete;
  [[nodiscard]] static Result<std::unique_ptr<ClockSource>>
  create(const ClockSourceHost * = nullptr);
  [[nodiscard]] Result<std::uint64_t> now();
  [[nodiscard]] ClockWaitResult wait_until(std::uint64_t deadline);
  void cancel() noexcept;
  [[nodiscard]] ClockSourceHost binding() noexcept;
};
} // namespace reemotion::runtime
