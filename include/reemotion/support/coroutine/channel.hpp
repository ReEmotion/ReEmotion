#pragma once

#include "reemotion/support/coroutine/scheduler.hpp"
#include "reemotion/support/mpsc_ring_buffer.hpp"
#include "reemotion/support/spsc_ring_buffer.hpp"

namespace reemotion::support::coroutine {
enum class ChannelStatus { success, would_block, closed, cancelled, busy };
struct ChannelTestAccess;

// Endpoints borrow both objects. Bind on the endpoint's Scheduler owner;
// unregister every endpoint before destroying either Scheduler or Channel.
// Producer count is fixed (default MPSC:8). Binding/notification bookkeeping
// uses a mutex; message storage remains the existing bounded ring.
template <class T, std::size_t Capacity, bool Multiple, std::uint32_t Producers>
class Channel {
  static_assert(Producers && (Multiple || Producers == 1));
  using Queue =
      std::conditional_t<Multiple, support::MpscRingBuffer<T, Capacity>,
                         support::SpscRingBuffer<T, Capacity>>;
  friend struct ChannelTestAccess;
  using WaitOperation = Scheduler::WaitOperation;
  static constexpr std::uint64_t closed_bit = UINT64_C(1) << 63;
  Queue queue_;
  // Closed flag plus admitted non-suspending send attempts. An admission
  // always completes publication or releases its count before returning.
  std::atomic<std::uint64_t> publication_{};
  std::mutex endpoints_mutex_;
  std::array<Scheduler *, Producers> senders_{};
  Scheduler *receiver_{};

  void notify_receiver() noexcept {
    std::lock_guard lock(endpoints_mutex_);
    if (receiver_)
      receiver_->notify();
  }
  void notify_senders() noexcept {
    std::lock_guard lock(endpoints_mutex_);
    for (auto *scheduler : senders_)
      if (scheduler)
        scheduler->notify();
  }
  bool admit() noexcept {
    auto state = publication_.load(std::memory_order_acquire);
    for (;;) {
      if (state & closed_bit)
        return false;
      if (state == closed_bit - 1)
        std::abort();
      if (publication_.compare_exchange_weak(state, state + 1,
                                             std::memory_order_acq_rel))
        return true;
    }
  }
  void finish(bool sent) noexcept {
    const auto before = publication_.fetch_sub(1, std::memory_order_acq_rel);
    if (sent || before == closed_bit + 1)
      notify_receiver();
  }
  ChannelStatus send_now(const T &value) noexcept {
    if (!admit())
      return ChannelStatus::closed;
    const bool sent = queue_.try_push(value);
    finish(sent);
    return sent ? ChannelStatus::success : ChannelStatus::would_block;
  }
  ChannelStatus receive_now(T &value) noexcept {
    if (queue_.try_pop(value)) {
      notify_senders();
      return ChannelStatus::success;
    }
    if (publication_.load(std::memory_order_acquire) == closed_bit) {
      // Publication may have completed between the first pop and this load.
      // At closed+zero there are no unpublished MPSC reservations left.
      if (queue_.try_pop(value)) {
        notify_senders();
        return ChannelStatus::success;
      }
      return ChannelStatus::closed;
    }
    return ChannelStatus::would_block;
  }
  void unbind(Scheduler &scheduler, std::uint32_t slot, bool receive) {
    scheduler.assert_owner();
    std::lock_guard lock(endpoints_mutex_);
    auto &binding = receive ? receiver_ : senders_[slot];
    if (binding != &scheduler)
      std::abort();
    binding = nullptr;
    scheduler.release_endpoint();
  }

public:
  Channel() = default;
  Channel(const Channel &) = delete;
  Channel &operator=(const Channel &) = delete;
  ~Channel() {
    std::lock_guard lock(endpoints_mutex_);
    if (receiver_ ||
        (publication_.load(std::memory_order_relaxed) & ~closed_bit))
      std::abort();
    for (auto *s : senders_)
      if (s)
        std::abort();
  }
  void close() noexcept {
    publication_.fetch_or(closed_bit, std::memory_order_acq_rel);
    notify_receiver();
    notify_senders();
  }

  template <bool Receive> class Endpoint {
    friend class Channel;
    Channel *channel_{};
    Scheduler *scheduler_{};
    std::uint32_t slot_{};
    bool pending_{};
    Endpoint(Channel &channel, Scheduler &scheduler, std::uint32_t slot)
        : channel_(&channel), scheduler_(&scheduler), slot_(slot) {}
    void check() const {
      if (!channel_)
        std::abort();
      scheduler_->assert_owner();
    }

  public:
    Endpoint(const Endpoint &) = delete;
    Endpoint &operator=(const Endpoint &) = delete;
    Endpoint &operator=(Endpoint &&) = delete;
    Endpoint(Endpoint &&other) noexcept {
      other.check();
      if (other.pending_)
        std::abort();
      channel_ = std::exchange(other.channel_, nullptr);
      scheduler_ = other.scheduler_;
      slot_ = other.slot_;
    }
    ~Endpoint() {
      if (pending_)
        std::abort();
      if (channel_)
        channel_->unbind(*scheduler_, slot_, Receive);
    }
    ChannelStatus try_send(const T &value)
      requires(!Receive)
    {
      check();
      return pending_ ? ChannelStatus::busy : channel_->send_now(value);
    }
    ChannelStatus try_receive(T &value)
      requires Receive
    {
      check();
      return pending_ ? ChannelStatus::busy : channel_->receive_now(value);
    }
    class SendWait {
      Endpoint &endpoint_;
      T value_;
      ChannelStatus status_ = ChannelStatus::would_block;
      bool armed_{};
      WaitOperation operation_{this, poll};
      static bool poll(void *context, bool cancelled) noexcept {
        auto &self = *static_cast<SendWait *>(context);
        self.status_ = cancelled
                           ? ChannelStatus::cancelled
                           : self.endpoint_.channel_->send_now(self.value_);
        return self.status_ != ChannelStatus::would_block;
      }

    public:
      SendWait(Endpoint &endpoint, const T &value)
          : endpoint_(endpoint), value_(value) {}
      SendWait(const SendWait &) = delete;
      SendWait(SendWait &&) = delete;
      ~SendWait() {
        if (armed_)
          std::abort();
      }
      bool await_ready() const noexcept { return false; }
      void await_suspend(Task::Handle handle) {
        endpoint_.check();
        if (endpoint_.pending_) {
          status_ = ChannelStatus::busy;
          operation_.poll = [](void *, bool) noexcept { return true; };
        } else {
          endpoint_.pending_ = armed_ = true;
        }
        endpoint_.scheduler_->suspend(handle, operation_);
      }
      ChannelStatus await_resume() noexcept {
        if (armed_) {
          endpoint_.pending_ = armed_ = false;
        }
        return status_;
      }
    };
    class ReceiveWait {
      Endpoint &endpoint_;
      T &value_;
      ChannelStatus status_ = ChannelStatus::would_block;
      bool armed_{};
      WaitOperation operation_{this, poll};
      static bool poll(void *context, bool cancelled) noexcept {
        auto &self = *static_cast<ReceiveWait *>(context);
        self.status_ = cancelled
                           ? ChannelStatus::cancelled
                           : self.endpoint_.channel_->receive_now(self.value_);
        return self.status_ != ChannelStatus::would_block;
      }

    public:
      ReceiveWait(Endpoint &endpoint, T &value)
          : endpoint_(endpoint), value_(value) {}
      ReceiveWait(const ReceiveWait &) = delete;
      ReceiveWait(ReceiveWait &&) = delete;
      ~ReceiveWait() {
        if (armed_)
          std::abort();
      }
      bool await_ready() const noexcept { return false; }
      void await_suspend(Task::Handle handle) {
        endpoint_.check();
        if (endpoint_.pending_) {
          status_ = ChannelStatus::busy;
          operation_.poll = [](void *, bool) noexcept { return true; };
        } else {
          endpoint_.pending_ = armed_ = true;
        }
        endpoint_.scheduler_->suspend(handle, operation_);
      }
      ChannelStatus await_resume() noexcept {
        if (armed_) {
          endpoint_.pending_ = armed_ = false;
        }
        return status_;
      }
    };
    [[nodiscard]] SendWait send(const T &value)
      requires(!Receive)
    {
      return {*this, value};
    }
    // Output must outlive the wait (normally a coroutine-local value).
    // Failed/cancelled receives leave it unchanged.
    [[nodiscard]] ReceiveWait receive(T &value)
      requires Receive
    {
      return {*this, value};
    }
  };
  using Sender = Endpoint<false>;
  using Receiver = Endpoint<true>;
  [[nodiscard]] Result<Sender> sender(Scheduler &scheduler) {
    scheduler.assert_owner();
    std::lock_guard lock(endpoints_mutex_);
    for (std::uint32_t i = 0; i < Producers; ++i) {
      if (senders_[i])
        continue;
      senders_[i] = &scheduler;
      scheduler.retain_endpoint();
      return Sender(*this, scheduler, i);
    }
    return failure(Error{std::make_error_code(std::errc::no_buffer_space),
                         "Channel sender capacity exhausted"});
  }
  [[nodiscard]] Result<Receiver> receiver(Scheduler &scheduler) {
    scheduler.assert_owner();
    std::lock_guard lock(endpoints_mutex_);
    if (receiver_)
      return failure(
          Error{std::make_error_code(std::errc::device_or_resource_busy),
                "Channel already has a receiver"});
    receiver_ = &scheduler;
    scheduler.retain_endpoint();
    return Receiver(*this, scheduler, 0);
  }
};
template <class T, std::size_t Capacity>
using SpscChannel = Channel<T, Capacity, false, 1>;
template <class T, std::size_t Capacity, std::uint32_t Producers = 8>
using MpscChannel = Channel<T, Capacity, true, Producers>;
} // namespace reemotion::support::coroutine
