#pragma once
#include <coroutine>
#include <cstddef>
#include <cstdlib>
#include <utility>

namespace reemotion::support::coroutine {
class Scheduler;
struct SchedulerTestAccess;

// Lazy, unique frame ownership. post transfers it only on success. Business
// outcomes belong to the coroutine body, not the scheduler.
class [[nodiscard]] Task {
public:
  struct promise_type;
  using Handle = std::coroutine_handle<promise_type>;
  struct promise_type {
    Scheduler *scheduler{};
    static void *operator new(std::size_t) noexcept;
    static void operator delete(void *) noexcept;
    static Task get_return_object_on_allocation_failure() noexcept {
      Task task;
      task.allocation_failed_ = true;
      return task;
    }
    Task get_return_object() noexcept {
      return Task(Handle::from_promise(*this));
    }
    std::suspend_always initial_suspend() const noexcept { return {}; }
    std::suspend_always final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}
    [[noreturn]] void unhandled_exception() const noexcept { std::abort(); }
  };
  Task() = default;
  Task(Task &&other) noexcept;
  Task &operator=(Task &&other) noexcept;
  ~Task();
  Task(const Task &) = delete;
  Task &operator=(const Task &) = delete;

private:
  friend class Scheduler;
  friend struct SchedulerTestAccess;
  explicit Task(Handle handle) : handle_(handle) {}
  Handle handle_{};
  bool allocation_failed_{};
};
} // namespace reemotion::support::coroutine
