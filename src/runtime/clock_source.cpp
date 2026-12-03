#include "reemotion/runtime/clock_source.hpp"
#include <atomic>
#include <cerrno>
#include <climits>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

namespace reemotion::runtime {
struct ClockSource::Impl {
  ClockSourceHost host{};
  std::atomic<bool> stopped{};
  int timer = -1, cancellation = -1;
  std::uint64_t last{};
  ~Impl() {
    if (timer >= 0)
      ::close(timer);
    if (cancellation >= 0)
      ::close(cancellation);
  }
  static std::uint64_t read(void *) {
    timespec t{};
    if (::clock_gettime(CLOCK_MONOTONIC, &t) || t.tv_sec < 0 || t.tv_nsec < 0 ||
        t.tv_nsec >= 1000000000 ||
        std::uint64_t(t.tv_sec) > (UINT64_MAX - t.tv_nsec) / 1000000000)
      return UINT64_MAX;
    return std::uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
  }
  static ClockWaitResult wait(void *p, std::uint64_t deadline) {
    auto &s = *static_cast<Impl *>(p);
    itimerspec setting{};
    setting.it_value.tv_sec = deadline / 1000000000;
    setting.it_value.tv_nsec = deadline % 1000000000;
    if (::timerfd_settime(s.timer, TFD_TIMER_ABSTIME, &setting, nullptr))
      return ClockWaitResult::failed;
    pollfd fds[]{{s.timer, POLLIN, 0}, {s.cancellation, POLLIN, 0}};
    for (;;) {
      if (s.stopped.load(std::memory_order_acquire))
        return ClockWaitResult::cancelled;
      const auto result = ::poll(fds, 2, -1);
      if (result < 0 && errno == EINTR)
        continue;
      if (result <= 0 || (fds[0].revents & ~POLLIN) ||
          (fds[1].revents & ~POLLIN))
        return ClockWaitResult::failed;
      if (fds[1].revents & POLLIN)
        return ClockWaitResult::cancelled;
      if (fds[0].revents & POLLIN) {
        std::uint64_t count{};
        ssize_t bytes;
        do {
          bytes = ::read(s.timer, &count, sizeof(count));
        } while (bytes < 0 && errno == EINTR);
        if (bytes != sizeof(count))
          return ClockWaitResult::failed;
        return s.stopped.load(std::memory_order_acquire)
                   ? ClockWaitResult::cancelled
                   : ClockWaitResult::ready;
      }
    }
  }
  static void wake(void *p) {
    auto &s = *static_cast<Impl *>(p);
    const std::uint64_t value = 1;
    while (::write(s.cancellation, &value, sizeof(value)) < 0 &&
           errno == EINTR) {
    }
  }
};
ClockSource::ClockSource(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
ClockSource::~ClockSource() = default;
Result<std::unique_ptr<ClockSource>>
ClockSource::create(const ClockSourceHost *host) {
  if (host && (!host->now || !host->wait_until || !host->cancel))
    return failure(Error{std::make_error_code(std::errc::invalid_argument),
                         "Incomplete monotonic clock backend"});
  auto p = std::make_unique<Impl>();
  if (host)
    p->host = *host;
  else {
    p->timer = ::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
    p->cancellation = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (p->timer < 0 || p->cancellation < 0)
      return failure(Error{std::error_code(errno, std::generic_category()),
                           "Cannot create monotonic wait handles"});
    p->host = {p.get(), Impl::read, Impl::wait, Impl::wake};
  }
  return std::unique_ptr<ClockSource>(new ClockSource(std::move(p)));
}
Result<std::uint64_t> ClockSource::now() {
  const auto value = impl_->host.now(impl_->host.opaque);
  if (value > INT64_MAX || value < impl_->last)
    return failure(Error{std::make_error_code(std::errc::io_error),
                         "Monotonic clock moved backwards or is out of range"});
  impl_->last = value;
  return value;
}
ClockWaitResult ClockSource::wait_until(std::uint64_t deadline) {
  if (impl_->stopped.load(std::memory_order_acquire))
    return ClockWaitResult::cancelled;
  if (deadline > INT64_MAX)
    return ClockWaitResult::failed;
  auto current = now();
  if (!current)
    return ClockWaitResult::failed;
  if (*current >= deadline)
    return ClockWaitResult::ready;
  return impl_->host.wait_until(impl_->host.opaque, deadline);
}
void ClockSource::cancel() noexcept {
  if (impl_->stopped.exchange(true, std::memory_order_acq_rel))
    return;
  impl_->host.cancel(impl_->host.opaque);
}
ClockSourceHost ClockSource::binding() noexcept {
  return {this,
          [](void *p) {
            auto value = static_cast<ClockSource *>(p)->now();
            return value ? *value : UINT64_MAX;
          },
          [](void *p, std::uint64_t time) {
            return static_cast<ClockSource *>(p)->wait_until(time);
          },
          [](void *p) { static_cast<ClockSource *>(p)->cancel(); }};
}
} // namespace reemotion::runtime
