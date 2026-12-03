#include "reemotion/support/coroutine/scheduler.hpp"
#include "reemotion/support/coroutine/notification.hpp"
#include <algorithm>
#include <cerrno>
#include <limits>
#include <new>
#include <time.h>

namespace reemotion::support::coroutine {
namespace {
Failure<Error> error(std::errc code, const char *message) {
  return failure(Error{std::make_error_code(code), message});
}
auto cancelled() {
  return error(std::errc::operation_canceled, "Scheduler stopped");
}
int monotonic_now(void *, std::uint64_t &out) {
  timespec time{};
  if (::clock_gettime(CLOCK_MONOTONIC, &time))
    return errno;
  if (time.tv_sec < 0 || time.tv_nsec < 0 || time.tv_nsec >= 1000000000 ||
      static_cast<std::uint64_t>(time.tv_sec) >
          (UINT64_MAX - time.tv_nsec) / 1000000000)
    return EOVERFLOW;
  out = static_cast<std::uint64_t>(time.tv_sec) * 1000000000 + time.tv_nsec;
  return 0;
}
} // namespace
void *Task::promise_type::operator new(std::size_t bytes) noexcept {
  return ::operator new(bytes, std::align_val_t{64}, std::nothrow);
}
void Task::promise_type::operator delete(void *address) noexcept {
  ::operator delete(address, std::align_val_t{64});
}
Task::Task(Task &&other) noexcept
    : handle_(std::exchange(other.handle_, {})),
      allocation_failed_(std::exchange(other.allocation_failed_, false)) {}
Task &Task::operator=(Task &&other) noexcept {
  if (this != &other) {
    if (handle_)
      handle_.destroy();
    handle_ = std::exchange(other.handle_, {});
    allocation_failed_ = std::exchange(other.allocation_failed_, false);
  }
  return *this;
}
Task::~Task() {
  if (handle_)
    handle_.destroy();
}

Scheduler::Scheduler() : clock_now_(monotonic_now) {
  initialization_error_ = ::pthread_mutex_init(&wake_mutex_, nullptr);
  if (initialization_error_)
    return;
  mutex_ready_ = true;
  pthread_condattr_t attributes;
  initialization_error_ = ::pthread_condattr_init(&attributes);
  if (initialization_error_)
    return;
  initialization_error_ =
      ::pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
  if (!initialization_error_) {
    initialization_error_ = ::pthread_cond_init(&wake_cond_, &attributes);
    cond_ready_ = !initialization_error_;
  }
  const auto destroyed = ::pthread_condattr_destroy(&attributes);
  if (!initialization_error_)
    initialization_error_ = destroyed;
}
Scheduler::~Scheduler() {
  const auto phase = phase_.load(std::memory_order_acquire);
  if (driving_.load() || phase == Phase::starting || used_.load() ||
      (publishers_.load() & ~closed_bit) || live_ || endpoints_)
    std::abort();
  if (cond_ready_ && ::pthread_cond_destroy(&wake_cond_))
    std::abort();
  if (mutex_ready_ && ::pthread_mutex_destroy(&wake_mutex_))
    std::abort();
}
bool Scheduler::stop_requested() const noexcept {
  return (publishers_.load(std::memory_order_acquire) & closed_bit) != 0;
}
void Scheduler::notify() noexcept {
  if (!cond_ready_)
    return;
  if (::pthread_mutex_lock(&wake_mutex_))
    std::abort();
  ++notification_;
  if (::pthread_cond_signal(&wake_cond_) ||
      ::pthread_mutex_unlock(&wake_mutex_))
    std::abort();
}
void Scheduler::stop() noexcept {
  publishers_.fetch_or(closed_bit, std::memory_order_acq_rel);
  notify();
}
bool Scheduler::admit_publisher() noexcept {
  auto state = publishers_.load(std::memory_order_acquire);
  do {
    if (state & closed_bit)
      return false;
    if (state == closed_bit - 1)
      std::abort();
  } while (!publishers_.compare_exchange_weak(state, state + 1,
                                              std::memory_order_acq_rel));
  return true;
}
void Scheduler::finish_publisher() noexcept {
  publishers_.fetch_sub(1, std::memory_order_acq_rel);
  // Notify for every completed publisher, including one that fills an earlier
  // reservation after a later producer has already notified the consumer.
  notify();
}
bool Scheduler::admit_task() noexcept {
  auto used = used_.load(std::memory_order_acquire);
  do {
    if (used == capacity)
      return false;
  } while (
      !used_.compare_exchange_weak(used, used + 1, std::memory_order_acq_rel));
  return true;
}
Result<void> Scheduler::post(Task &&task) {
  if (initialization_error_)
    return failure(
        Error{std::error_code(initialization_error_, std::generic_category()),
              "Cannot initialize coroutine wait"});
  if (!task.handle_)
    return error(task.allocation_failed_ ? std::errc::not_enough_memory
                                         : std::errc::invalid_argument,
                 task.allocation_failed_ ? "Task allocation failed"
                                         : "Empty Task");
  if (!admit_publisher())
    return cancelled();
  if (!admit_task()) {
    finish_publisher();
    return error(std::errc::no_buffer_space, "Scheduler capacity exhausted");
  }
  const auto handle = std::exchange(task.handle_, {});
  if (!incoming_.try_push(handle.address())) {
    task.handle_ = handle;
    used_.fetch_sub(1, std::memory_order_acq_rel);
    finish_publisher();
    return error(std::errc::no_buffer_space, "Scheduler submission queue full");
  }
  finish_publisher();
  return {};
}
void Scheduler::assert_owner() const noexcept {
  const auto phase = phase_.load(std::memory_order_acquire);
  if ((phase != Phase::bound && phase != Phase::finished) ||
      owner_ != std::this_thread::get_id())
    std::abort();
}
void Scheduler::check_current(Task::Handle handle) const {
  assert_owner();
  if (!current_ || records_[*current_].state != State::running ||
      records_[*current_].handle != handle ||
      handle.promise().scheduler != this)
    std::abort();
}
void Scheduler::enqueue(std::uint32_t slot, bool next) {
  auto &queue = next ? next_ : ready_;
  if (queue.count == capacity)
    std::abort();
  queue.slots[(queue.head + queue.count) % capacity] = slot;
  ++queue.count;
  records_[slot].state = State::ready;
}
void Scheduler::drain_incoming(bool next) {
  void *address{};
  // No body runs during this admission pass, so the shared task credit bounds
  // the readable prefix. A reserved unpublished MPSC head ends this pass.
  while (incoming_.try_pop(address)) {
    const auto handle = Task::Handle::from_address(address);
    if (stop_requested()) {
      handle.destroy();
      used_.fetch_sub(1, std::memory_order_acq_rel);
      continue;
    }
    std::uint32_t slot{};
    while (slot < capacity && records_[slot].state != State::empty)
      ++slot;
    if (slot == capacity)
      std::abort();
    records_[slot].handle = handle;
    handle.promise().scheduler = this;
    enqueue(slot, next);
    ++live_;
  }
}
void Scheduler::recycle(std::uint32_t slot) {
  records_[slot].handle.destroy();
  records_[slot] = {};
  --live_;
  used_.fetch_sub(1, std::memory_order_acq_rel);
}
void Scheduler::fail(int code, const char *message) {
  if (!failure_)
    failure_ = Error{std::error_code(code, std::generic_category()), message};
  stop();
}
bool Scheduler::read_time() {
  std::uint64_t now{};
  const auto code = clock_now_(clock_context_, now);
  if (code || (have_time_ && now < now_)) {
    fail(code ? code : EINVAL, "Cannot advance monotonic coroutine clock");
    return false;
  }
  now_ = now;
  have_time_ = true;
  return true;
}
void Scheduler::suspend(Task::Handle handle, WaitOperation &operation) {
  check_current(handle);
  if (!operation.poll)
    std::abort();
  auto &r = records_[*current_];
  r.wait = &operation;
  r.state = State::waiting;
  if (wait_order_ == UINT64_MAX)
    fail(EOVERFLOW, "Coroutine wait order exhausted");
  else
    r.wait_order = ++wait_order_;
  // Check once after registration; the run-loop notification handshake covers
  // publication between later polling and the actual cond wait.
  if ((!operation.deadline || operation.interruptible || stop_requested()) &&
      operation.poll(operation.context, stop_requested())) {
    r.wait = nullptr;
    enqueue(*current_, true);
  }
}
void Scheduler::scan_waiters(bool next, bool timers_enabled) {
  std::array<std::uint32_t, capacity> timers{};
  std::uint32_t timer_count{};
  const bool stopped = stop_requested();
  for (std::uint32_t i = 0; i < capacity; ++i) {
    auto &r = records_[i];
    if (r.state != State::waiting)
      continue;
    if (r.wait->deadline && !stopped) {
      if (r.wait->interruptible && r.wait->poll(r.wait->context, false)) {
        r.wait = nullptr;
        enqueue(i, next);
      } else if (timers_enabled && r.wait->deadline <= now_)
        timers[timer_count++] = i;
    } else if (r.wait->poll(r.wait->context, stopped)) {
      r.wait = nullptr;
      enqueue(i, next);
    }
  }
  std::sort(timers.begin(), timers.begin() + timer_count, [&](auto a, auto b) {
    const auto &x = records_[a], &y = records_[b];
    return x.wait->deadline != y.wait->deadline
               ? x.wait->deadline < y.wait->deadline
               : x.wait_order < y.wait_order;
  });
  for (std::uint32_t n = 0; n < timer_count; ++n) {
    auto &r = records_[timers[n]];
    r.wait->expired = true;
    if (r.wait->poll(r.wait->context, stop_requested())) {
      r.wait = nullptr;
      enqueue(timers[n], next);
    }
  }
}
void Scheduler::step() {
  const auto slot = ready_.slots[ready_.head];
  ready_.head = (ready_.head + 1) % capacity;
  --ready_.count;
  auto &r = records_[slot];
  if (!r.started && stop_requested()) {
    recycle(slot);
    return;
  }
  r.started = true;
  current_ = slot;
  r.state = State::running;
  r.handle.resume();
  current_.reset();
  if (r.handle.done()) {
    if (r.wait)
      std::abort();
    recycle(slot);
  } else if (r.state == State::running)
    std::abort();
}
Result<void> Scheduler::enter_driver() {
  bool expected = false;
  if (!driving_.compare_exchange_strong(expected, true,
                                        std::memory_order_acq_rel))
    return error(std::errc::operation_in_progress,
                 "Concurrent or recursive scheduler drive");
  const auto phase = phase_.load(std::memory_order_acquire);
  if (phase == Phase::fresh) {
    phase_.store(Phase::starting, std::memory_order_release);
    owner_ = std::this_thread::get_id();
    phase_.store(Phase::bound, std::memory_order_release);
  } else if (owner_ != std::this_thread::get_id()) {
    driving_.store(false, std::memory_order_release);
    return error(std::errc::operation_not_permitted,
                 "Scheduler belongs to another thread");
  }
  return {};
}
Result<PollState> Scheduler::poll_round() {
  if (phase_.load(std::memory_order_acquire) == Phase::finished) {
    if (failure_)
      return failure(*failure_);
    return PollState::stopped;
  }
  if (initialization_error_)
    fail(initialization_error_, "Cannot initialize coroutine wait");
  if (ready_.count)
    std::abort();
  std::swap(ready_, next_);
  drain_incoming(false);
  // Exactly one timeout pass, before executing any body in this round.
  if (!stop_requested())
    read_time();
  scan_waiters(false, true);
  while (ready_.count)
    step();
  // Admit mid-round submissions only to the next queue. Readiness can change
  // during a body; non-timer waits may commit here, but sleep expiry is never
  // checked a second time in this round. Cancellation is not a timeout check.
  drain_incoming(true);
  scan_waiters(true, false);
  if (stop_requested() && quiescent()) {
    phase_.store(Phase::finished, std::memory_order_release);
    if (failure_)
      return failure(*failure_);
    return PollState::stopped;
  }
  return next_.count ? PollState::ready : PollState::idle;
}
Result<PollState> Scheduler::poll() {
  auto entered = enter_driver();
  if (!entered)
    return failure(entered.error());
  auto result = poll_round();
  driving_.store(false, std::memory_order_release);
  return result;
}
std::uint64_t Scheduler::next_deadline() const {
  std::uint64_t deadline{};
  for (const auto &r : records_)
    if (r.state == State::waiting && r.wait->deadline &&
        (!deadline || r.wait->deadline < deadline))
      deadline = r.wait->deadline;
  return deadline;
}
Result<void> Scheduler::run() { return drive(false); }
Result<void> Scheduler::run_until_complete() { return drive(true); }
bool Scheduler::quiescent() const noexcept {
  // Read publisher admission first: a producer admitted before this observation
  // either remains in flight or has resolved its task credit, visible below.
  // With no owner-side work running here, a later admission may be ordered
  // after this completion check. Reading used_ first could instead miss an
  // earlier publisher that acquires its credit and finishes between the reads.
  return (publishers_.load(std::memory_order_acquire) & ~closed_bit) == 0 &&
         used_.load(std::memory_order_acquire) == 0;
}
Result<void> Scheduler::drive(bool until_complete) {
  auto entered = enter_driver();
  if (!entered)
    return entered;
  if (!until_complete) {
    if (run_started_) {
      driving_.store(false, std::memory_order_release);
      return error(std::errc::operation_in_progress,
                   "Scheduler run may be called only once");
    }
    run_started_ = true;
  }
  for (;;) {
    std::uint64_t seen{};
    if (mutex_ready_) {
      if (::pthread_mutex_lock(&wake_mutex_))
        std::abort();
      seen = notification_;
      if (::pthread_mutex_unlock(&wake_mutex_))
        std::abort();
    }
    auto result = poll_round();
    if (!result || *result == PollState::stopped) {
      driving_.store(false, std::memory_order_release);
      if (!result)
        return failure(result.error());
      return {};
    }
    if (*result == PollState::ready)
      continue;
    if (until_complete && quiescent()) {
      driving_.store(false, std::memory_order_release);
      return {};
    }
    const auto deadline = stop_requested() ? 0 : next_deadline();
    if (::pthread_mutex_lock(&wake_mutex_))
      std::abort();
    int status{};
    while (notification_ == seen && !status) {
      if (deadline) {
        const timespec until{static_cast<time_t>(deadline / 1000000000),
                             static_cast<long>(deadline % 1000000000)};
        status = ::pthread_cond_timedwait(&wake_cond_, &wake_mutex_, &until);
      } else
        status = ::pthread_cond_wait(&wake_cond_, &wake_mutex_);
    }
    if (::pthread_mutex_unlock(&wake_mutex_))
      std::abort();
    if (status && status != ETIMEDOUT)
      fail(status, "Coroutine condition wait failed");
  }
}
void Scheduler::YieldAwaiter::await_suspend(Task::Handle handle) {
  scheduler_.check_current(handle);
  scheduler_.enqueue(*scheduler_.current_);
}
Result<void> Scheduler::YieldAwaiter::await_resume() {
  if (scheduler_.stop_requested())
    return cancelled();
  return {};
}
bool Scheduler::SleepAwaiter::poll(void *context, bool stopped) noexcept {
  auto &self = *static_cast<SleepAwaiter *>(context);
  if (stopped) {
    self.result_ = cancelled();
    return true;
  }
  return self.scheduler_.now_ >= self.operation_.deadline;
}
Result<void> Scheduler::SleepAwaiter::await_resume() {
  if (result_ && scheduler_.stop_requested())
    return cancelled();
  return std::move(result_);
}
void Scheduler::SleepAwaiter::await_suspend(Task::Handle handle) {
  auto &s = scheduler_;
  s.check_current(handle);
  if (s.stop_requested())
    result_ = cancelled();
  else if (duration_.count() < 0)
    result_ = error(std::errc::invalid_argument, "Negative coroutine sleep");
  else if (!s.read_time())
    result_ = cancelled();
  else if (static_cast<std::uint64_t>(duration_.count()) > UINT64_MAX - s.now_)
    result_ =
        error(std::errc::value_too_large, "Coroutine sleep deadline overflow");
  else {
    const auto deadline =
        s.now_ + static_cast<std::uint64_t>(duration_.count());
    if (deadline / 1000000000 >
        static_cast<std::uint64_t>(std::numeric_limits<time_t>::max()))
      result_ = error(std::errc::value_too_large,
                      "Coroutine sleep deadline exceeds platform clock");
    else
      operation_.deadline = deadline;
  }
  if (!result_ || duration_.count() == 0) {
    operation_.poll = [](void *, bool) noexcept { return true; };
    operation_.deadline = 0;
  }
  s.suspend(handle, operation_);
}
void Scheduler::retain_endpoint() {
  assert_owner();
  if (endpoints_ == UINT32_MAX)
    std::abort();
  ++endpoints_;
}
void Scheduler::release_endpoint() {
  assert_owner();
  if (!endpoints_)
    std::abort();
  --endpoints_;
}

Notification::~Notification() {
  if (waiter_)
    std::abort();
}
void Notification::notify() noexcept {
  std::lock_guard lock(mutex_);
  if (sequence_.fetch_add(1, std::memory_order_release) == UINT64_MAX)
    std::abort();
  if (waiter_)
    waiter_->notify();
}
Notification::Awaiter::~Awaiter() {
  if (bound_) {
    std::lock_guard lock(notice_.mutex_);
    notice_.waiter_ = nullptr;
    scheduler_.release_endpoint();
  }
}
bool Notification::Awaiter::poll(void *p, bool cancelled) noexcept {
  auto &s = *static_cast<Awaiter *>(p);
  if (cancelled) {
    s.result_ = error(std::errc::operation_canceled, "Notification cancelled");
    return true;
  }
  if (!s.result_)
    return true;
  if (s.notice_.sequence() != s.observed_)
    return true;
  if (s.operation_.expired) {
    s.result_ = WakeReason::timeout;
    return true;
  }
  return false;
}
void Notification::Awaiter::await_suspend(Task::Handle handle) {
  auto &s = scheduler_;
  s.check_current(handle);
  {
    std::lock_guard lock(notice_.mutex_);
    if (notice_.waiter_)
      std::abort();
    notice_.waiter_ = &s;
    bound_ = true;
    s.retain_endpoint();
  }
  operation_.interruptible = true;
  if (duration_) {
    if (duration_->count() < 0)
      result_ =
          error(std::errc::invalid_argument, "Negative notification wait");
    else if (!s.read_time())
      result_ = error(std::errc::io_error, "Notification clock failed");
    else if (static_cast<std::uint64_t>(duration_->count()) >
                 UINT64_MAX - s.now_ ||
             (s.now_ + duration_->count()) / 1000000000 >
                 static_cast<std::uint64_t>(std::numeric_limits<time_t>::max()))
      result_ =
          error(std::errc::value_too_large, "Notification deadline overflow");
    else
      operation_.deadline = s.now_ + duration_->count();
    if (duration_->count() == 0)
      operation_.expired = true;
  }
  s.suspend(handle, operation_);
}
Result<WakeReason> Notification::Awaiter::await_resume() {
  if (scheduler_.stop_requested())
    return error(std::errc::operation_canceled, "Notification cancelled");
  return std::move(result_);
}
} // namespace reemotion::support::coroutine
