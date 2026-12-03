#pragma once
#include "reemotion/support/coroutine/scheduler.hpp"
#include <mutex>

namespace reemotion::support::coroutine {
enum class WakeReason { notified, timeout };

// A coalesced, versioned wakeup, not a message queue. One owner-side waiter;
// notify/sequence are cross-thread. Synchronize producers before destruction.
class Notification {
  std::atomic<std::uint64_t> sequence_{};
  std::mutex mutex_;
  Scheduler *waiter_{};

public:
  ~Notification();
  std::uint64_t sequence() const noexcept {
    return sequence_.load(std::memory_order_acquire);
  }
  void notify() noexcept;
  class Awaiter {
    Notification &notice_;
    Scheduler &scheduler_;
    std::uint64_t observed_;
    std::optional<std::chrono::nanoseconds> duration_;
    Result<WakeReason> result_{WakeReason::notified};
    Scheduler::WaitOperation operation_{this, poll};
    bool bound_{};
    static bool poll(void *, bool) noexcept;

  public:
    Awaiter(Notification &n, Scheduler &s, std::uint64_t observed,
            std::optional<std::chrono::nanoseconds> duration)
        : notice_(n), scheduler_(s), observed_(observed), duration_(duration) {}
    Awaiter(const Awaiter &) = delete;
    ~Awaiter();
    bool await_ready() const noexcept { return false; }
    void await_suspend(Task::Handle);
    Result<WakeReason> await_resume();
  };
  Awaiter wait(Scheduler &s, std::uint64_t observed) {
    return {*this, s, observed, {}};
  }
  Awaiter wait_for(Scheduler &s, std::uint64_t observed,
                   std::chrono::nanoseconds duration) {
    return {*this, s, observed, duration};
  }
};
} // namespace reemotion::support::coroutine
