#pragma once
#include "reemotion/support/coroutine/task.hpp"
#include "reemotion/support/mpsc_ring_buffer.hpp"
#include "reemotion/support/result.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <pthread.h>
#include <thread>

namespace reemotion::support::coroutine {
class Notification;
template <class T, std::size_t Capacity, bool Multiple, std::uint32_t Producers>
class Channel;

// ready: next-round work; idle: only waits/no work; stopped: fully drained.
// idle does not mean completion or promise no concurrent incoming publication.
enum class PollState { ready, idle, stopped };

class Scheduler {
public:
  static constexpr std::uint32_t capacity = 64;
  class YieldAwaiter;
  class SleepAwaiter;
  Scheduler();
  ~Scheduler();
  Scheduler(const Scheduler &) = delete;
  Scheduler &operator=(const Scheduler &) = delete;
  // Cross-thread safe; capacity failure never waits or consumes task.
  [[nodiscard]] Result<void> post(Task &&task);
  // Bind on the first driver call. poll executes one round without cond waits.
  [[nodiscard]] Result<PollState> poll();
  // May follow poll on the same owner. Empty means wait, not completion.
  [[nodiscard]] Result<void> run();
  // Wait through timers/Channels until all accepted work is reclaimed. May be
  // called repeatedly on the owner; natural completion does not close post.
  // A post admitted after the completion check belongs to a later drive.
  [[nodiscard]] Result<void> run_until_complete();
  void stop() noexcept;
  [[nodiscard]] bool stop_requested() const noexcept;
  // Requeue at the current round's tail, without a retry budget.
  [[nodiscard]] YieldAwaiter yield() noexcept;
  // Zero defers to the next round. Expiry is checked once at round start.
  [[nodiscard]] SleepAwaiter sleep(std::chrono::nanoseconds duration);

private:
  template <class T, std::size_t Capacity, bool Multiple,
            std::uint32_t Producers>
  friend class Channel;
  friend struct SchedulerTestAccess;
  friend class Notification;
  struct WaitOperation {
    void *context{};
    bool (*poll)(void *, bool cancelled) noexcept {};
    std::uint64_t deadline{};
    bool interruptible{}, expired{};
  };
  enum class Phase { fresh, starting, bound, finished };
  enum class State { empty, ready, running, waiting };
  struct Record {
    Task::Handle handle{};
    State state{};
    bool started{};
    WaitOperation *wait{};
    std::uint64_t wait_order{};
  };
  struct ReadyQueue {
    std::array<std::uint32_t, capacity> slots{};
    std::uint32_t head{}, count{};
  };
  static constexpr std::uint64_t closed_bit = UINT64_C(1) << 63;
  MpscRingBuffer<void *, capacity> incoming_;
  std::atomic<std::uint64_t>
      publishers_{};                  // Closed flag + admitted post calls.
  std::atomic<std::uint32_t> used_{}; // Queued + publishing + owner records.
  std::atomic<Phase> phase_{Phase::fresh};
  std::atomic<bool> driving_{};
  bool run_started_{};
  std::thread::id owner_;
  std::array<Record, capacity> records_{};
  ReadyQueue ready_, next_;
  std::uint32_t live_{}, endpoints_{};
  std::optional<std::uint32_t> current_;
  std::uint64_t now_{}, wait_order_{};
  bool have_time_{};
  pthread_mutex_t wake_mutex_{};
  pthread_cond_t wake_cond_{};
  bool mutex_ready_{}, cond_ready_{};
  int initialization_error_{};
  std::uint64_t notification_{};
  std::optional<Error> failure_;
  // Private backend binding permits deterministic time/failure tests without
  // exposing a second clock or configuration path to library callers.
  void *clock_context_{};
  int (*clock_now_)(void *, std::uint64_t &){};
  void assert_owner() const noexcept;
  void check_current(Task::Handle) const;
  void notify() noexcept;
  bool admit_publisher() noexcept;
  void finish_publisher() noexcept;
  bool admit_task() noexcept;
  [[nodiscard]] Result<void> enter_driver();
  [[nodiscard]] Result<void> drive(bool until_complete);
  bool quiescent() const noexcept;
  [[nodiscard]] Result<PollState> poll_round();
  void drain_incoming(bool next);
  void recycle(std::uint32_t);
  void enqueue(std::uint32_t, bool next = false);
  void suspend(Task::Handle, WaitOperation &);
  void scan_waiters(bool next, bool timers);
  void step();
  bool read_time();
  void fail(int, const char *);
  void retain_endpoint();
  void release_endpoint();
  std::uint64_t next_deadline() const;
};

class Scheduler::YieldAwaiter {
  friend class Scheduler;
  Scheduler &scheduler_;
  explicit YieldAwaiter(Scheduler &scheduler) : scheduler_(scheduler) {}

public:
  bool await_ready() const noexcept { return false; }
  void await_suspend(Task::Handle);
  [[nodiscard]] Result<void> await_resume();
};

class Scheduler::SleepAwaiter {
  friend class Scheduler;
  Scheduler &scheduler_;
  std::chrono::nanoseconds duration_;
  Result<void> result_{};
  WaitOperation operation_{this, poll};
  SleepAwaiter(Scheduler &scheduler, std::chrono::nanoseconds duration)
      : scheduler_(scheduler), duration_(duration) {}
  static bool poll(void *, bool) noexcept;

public:
  SleepAwaiter(const SleepAwaiter &) = delete;
  SleepAwaiter(SleepAwaiter &&) = delete;
  bool await_ready() const noexcept { return false; }
  void await_suspend(Task::Handle);
  [[nodiscard]] Result<void> await_resume();
};
inline Scheduler::YieldAwaiter Scheduler::yield() noexcept {
  return YieldAwaiter(*this);
}
inline Scheduler::SleepAwaiter
Scheduler::sleep(std::chrono::nanoseconds duration) {
  return SleepAwaiter(*this, duration);
}
} // namespace reemotion::support::coroutine
