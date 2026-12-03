#include "reemotion/gs/gs.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include "reemotion/support/spsc_ring_buffer.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <optional>

namespace reemotion::gs {
namespace {
constexpr std::size_t payload_capacity = 32U << 20;
struct Command {
  std::uint64_t sequence{}, offset{}, value{}, high{};
  unsigned kind{}, address{}, size{};
};
struct Reply {
  std::uint64_t sequence{}, released{};
  std::uint64_t signal_label{};
  unsigned events{};
  bool failed{};
  std::uint32_t read_size{}, available{};
  bool fifo{};
};
} // namespace
struct Transport::Impl {
  support::SpscRingBuffer<Command, 1024> commands;
  support::SpscRingBuffer<Reply, 1024> replies;
  std::unique_ptr<std::byte[]> payload =
      std::make_unique<std::byte[]>(payload_capacity);
  // Producer-owned counters/register shadows; consumer never reads them.
  std::uint64_t submitted{}, released{}, written{};
  std::uint64_t acknowledged{};
  std::array<std::uint64_t, 256> registers{};
  std::array<std::uint64_t, 5> cleared{};
  std::uint64_t reset_sequence{}, read_sequence{}, gif_sequence{},
      drain_sequence{};
  std::uint32_t read_size{}, read_available{};
  bool bus_reverse{};
  // Consumer fills this before publishing a FIFO reply. The producer copies
  // it before publishing another FIFO request, using the same SPSC ordering.
  std::array<std::byte, 65536> reverse_payload{};
  std::uint64_t csr = 0x1b004000, imr = 0x7f00, frame{};
  // Main-thread endpoint and published observations are separate.
  std::uint64_t consumed{};
  std::optional<Reply> pending_reply;
  std::optional<Error> backend_error;
  std::atomic<std::uint64_t> presentations{};
  std::atomic<bool> stopped{}, failed{};
  void *wake_owner{};
  void (*wake)(void *){};
  std::mutex mutex;
  std::condition_variable condition;
  std::atomic<bool> have_reply_wake{};
  void *reply_wake_owner{};
  void (*reply_wake)(void *){};
  void notify_reply() {
    if (have_reply_wake.load(std::memory_order_acquire)) {
      std::lock_guard lock(mutex);
      if (reply_wake)
        reply_wake(reply_wake_owner);
    }
  }
  void poll() {
    Reply reply;
    bool received = false;
    while (replies.try_pop(reply)) {
      received = true;
      acknowledged = reply.sequence;
      released = reply.released;
      for (unsigned bit = 0; bit < 5; ++bit)
        if ((reply.events & (1u << bit)) && reply.sequence > cleared[bit])
          csr |= 1u << bit;
      if (reply.sequence >= reset_sequence)
        registers[0x18] = reply.signal_label;
      if (reply.fifo && reply.sequence >= reset_sequence) {
        read_sequence = reply.sequence;
        read_size = reply.read_size;
        read_available = reply.available;
      }
      if (reply.failed)
        failed.store(true);
    }
    // Returning reply space may unblock the main owner even without a new
    // command. SDL notifications are hints; the host loop also has a timeout.
    if (received && wake)
      wake(wake_owner);
  }
  bool available() {
    poll();
    return !stopped.load(std::memory_order_acquire) &&
           !failed.load(std::memory_order_acquire);
  }
  void wait() {
    // The rings stay lock-free. This bounded wait is only the slow path;
    // timeout also prevents a lost notification from stranding shutdown.
    std::unique_lock lock(mutex);
    condition.wait_for(lock, std::chrono::milliseconds(1));
  }
  bool submit(Command c, std::span<const std::byte> bytes = {}) {
    if (bytes.size() > payload_capacity)
      return false;
    while (available() && written - released + bytes.size() > payload_capacity)
      wait();
    if (!available())
      return false;
    c.offset = written;
    c.size = bytes.size();
    c.sequence = submitted + 1;
    const auto start = written % payload_capacity,
               first = std::min(bytes.size(), payload_capacity - start);
    if (!bytes.empty()) {
      std::memcpy(payload.get() + start, bytes.data(), first);
      std::memcpy(payload.get(), bytes.data() + first, bytes.size() - first);
    }
    while (!commands.try_push(c)) {
      if (!available())
        return false;
      wait();
    }
    written += bytes.size();
    ++submitted;
    if (wake)
      wake(wake_owner);
    return true;
  }
  static std::uint32_t read(void *p, std::uint64_t a, std::uint32_t w,
                            std::uint64_t &out) {
    auto &s = *static_cast<Impl *>(p);
    if (!s.available())
      return 4;
    if ((w != 4 && w != 8) || (a & (w - 1)) || (a & 8))
      return 3;
    const auto base = unsigned(a) & ~15U;
    std::uint64_t value;
    if (base == 0x12001000) {
      // A pending backend batch cannot progress on this execution owner.
      // Wait for its actual ordered reply instead of burning EE polling work;
      // no FINISH bit or guest virtual-time delta is manufactured here.
      if (a == 0x12001000 && !(s.csr & 2) && s.cleared[1] > s.reset_sequence &&
          s.gif_sequence > s.cleared[1]) {
        const auto sequence = s.gif_sequence;
#if REEMOTION_ENABLE_PROFILING
        profiling::SegmentScope wait(profiling::PointKind::pacing, sequence, 5);
#endif
        while (s.available() && s.acknowledged < sequence)
          s.wait();
        if (!s.available())
          return 4;
      }
      value = s.csr;
    } else if (base == 0x12001010)
      value = s.imr;
    else if (base == 0x12001080)
      value = s.registers[0x18];
    else if (a >= 0x12000000 && a < 0x12000100)
      value = s.registers[(a >> 4) & 255];
    else if (base == 0x10003020)
      value = 0; // Serialized Path3, no competing paths.
    else if (base == 0x10003000 || base == 0x10003010)
      value = s.registers[0x30 + ((a >> 4) & 1)];
    else
      return 3;
    out = w == 4 ? (value >> ((a & 4) * 8)) & 0xffffffff : value;
    return 0;
  }
  static std::uint32_t write(void *p, std::uint64_t a, std::uint32_t w,
                             std::uint64_t lo, std::uint64_t hi) {
    auto &s = *static_cast<Impl *>(p);
    if (!s.available())
      return 4;
    if (a == 0x10006000 && w == 16) {
      std::array<std::byte, 16> data{};
      for (unsigned i = 0; i < 8; ++i) {
        data[i] = std::byte(lo >> (i * 8));
        data[i + 8] = std::byte(hi >> (i * 8));
      }
      return gif(p, data) ? 0 : 4;
    }
    if ((w != 4 && w != 8) || (a & (w - 1)) || (a & 8))
      return 3;
    const unsigned base = unsigned(a) & ~15U;
    if (a >= 0x10003000 && a <= 0x10003020) {
      if (w != 4 || a == 0x10003020)
        return 3;
      if (a == 0x10003010 && (lo & ~1ULL))
        return 3;
      if (a == 0x10003000 && (lo & ~9ULL))
        return 3;
      s.registers[0x30 + ((a >> 4) & 1)] = lo;
      return 0;
    }
    if (!((a >= 0x12000000 && a < 0x12000100) || base == 0x12001000 ||
          base == 0x12001010 || base == 0x12001040))
      return 3;
    if (base == 0x12001040 && ((a & 4) || lo > 1))
      return 3;
    auto value = lo;
    const auto index = (a >> 4) & 255;
    if (w == 4) {
      const auto shift = (a & 4) * 8;
      // CSR is write-one-to-clear, so an unwritten half must contribute zero.
      const auto previous = base == 0x12001000   ? 0
                            : base == 0x12001010 ? s.imr
                                                 : s.registers[index];
      value =
          (previous & ~(0xffffffffULL << shift)) | ((lo & 0xffffffff) << shift);
    }
    if (!s.submit({.value = value, .kind = 1, .address = base}))
      return 4;
    if (base != 0x12001000 && base != 0x12001010 && base != 0x12001040)
      s.registers[index] = value;
    if (base == 0x12001040)
      s.bus_reverse = value & 1;
    if (base == 0x12001000) {
      s.csr &= ~(value & 31);
      for (unsigned bit = 0; bit < 5; ++bit)
        if (value & (1u << bit))
          s.cleared[bit] = s.submitted;
      if (value & 0x200) {
        s.cleared.fill(s.submitted);
        s.reset_sequence = s.submitted;
        std::fill_n(s.registers.begin(), 16, 0);
        s.registers[0x18] = 0;
        s.csr = 0x1b004000;
        s.imr = 0x7f00;
        s.bus_reverse = false;
        s.read_size = s.read_available = 0;
      }
    }
    if (base == 0x12001010)
      s.imr = value;
    return 0;
  }
  static bool reset_gif(void *p) {
    return static_cast<Impl *>(p)->submit({.kind = 5});
  }
  static bool gif_path(void *p, std::uint32_t path,
                       std::span<const std::byte> bytes) {
    auto &s = *static_cast<Impl *>(p);
    if (path < 1 || path > 3 || bytes.size() % 16 || s.bus_reverse)
      return false;
    if (!s.submit({.kind = 2, .address = path}, bytes))
      return false;
    s.gif_sequence = s.submitted;
    return true;
  }
  static bool gif(void *p, std::span<const std::byte> bytes) {
    auto &s = *static_cast<Impl *>(p);
    if (bytes.size() % 16 || s.bus_reverse)
      return false;
    return gif_path(p, 3, bytes);
  }
  static std::uint32_t read_fifo(void *p, std::span<std::byte> bytes,
                                 std::uint32_t &available) {
    auto &s = *static_cast<Impl *>(p);
    if (bytes.size() > s.reverse_payload.size() || bytes.size() % 4 ||
        (!bytes.empty() && !s.bus_reverse))
      return 3;
    if (!s.submit({.value = bytes.size(), .kind = 4}))
      return 4;
    const auto sequence = s.submitted;
    while (s.available() && s.read_sequence < sequence)
      s.wait();
    if (!s.available() || s.read_sequence != sequence ||
        s.read_size != bytes.size())
      return 4;
    std::copy_n(s.reverse_payload.begin(), bytes.size(), bytes.begin());
    available = s.read_available;
    return 0;
  }
  static bool interrupt(void *p) {
    auto &s = *static_cast<Impl *>(p);
    s.poll();
    return (s.csr & (~(s.imr >> 8)) & 31) != 0;
  }
  static bool quiescent(void *p) {
    const auto &s = *static_cast<Impl *>(p);
    // Payload release cannot prove completion: commands without bytes still
    // produce effects/replies. Compare the actual command sequence instead.
    return s.acknowledged == s.submitted &&
           !s.stopped.load(std::memory_order_acquire) &&
           !s.failed.load(std::memory_order_acquire) &&
           !(s.csr & (~(s.imr >> 8)) & 31);
  }
  static std::uint32_t drain(void *p, void *owner, void (*notify)(void *)) {
    auto &s = *static_cast<Impl *>(p);
    {
      std::lock_guard lock(s.mutex);
      s.reply_wake_owner = owner;
      s.reply_wake = notify;
      s.have_reply_wake.store(notify != nullptr, std::memory_order_release);
    }
    if (!s.available())
      return 4;
    if (!notify) {
      s.drain_sequence = 0;
      return s.acknowledged == s.submitted ? 0 : 5;
    }
    if (!s.drain_sequence || (s.acknowledged >= s.drain_sequence &&
                              s.submitted > s.drain_sequence)) {
      // The existing command ring carries an explicit GPU completion boundary.
      // A normal reply only acknowledges CPU recording. Do not block the EE
      // coroutine here when the ring is full.
      Command c{.sequence = s.submitted + 1, .offset = s.written, .kind = 6};
      if (!s.commands.try_push(c)) {
        if (s.wake)
          s.wake(s.wake_owner);
        return 5;
      }
      s.drain_sequence = ++s.submitted;
      if (s.wake)
        s.wake(s.wake_owner);
    }
    return s.acknowledged >= s.drain_sequence ? 0 : 5;
  }
  static bool advance(void *p, std::uint64_t frame) {
    auto &s = *static_cast<Impl *>(p);
    if (!s.available())
      return false;
    if (frame <= s.frame)
      return true;
    s.csr |= 8;
    if ((frame - s.frame) & 1)
      s.csr ^= 0x2000;
    s.frame = frame;
    return s.submit({.value = (s.csr >> 13) & 1, .kind = 3});
  }
};
Transport::Transport() : impl_(std::make_unique<Impl>()) {}
Transport::~Transport() = default;
Port Transport::port() {
  return {impl_.get(),     Impl::read,      Impl::write,     Impl::gif,
          Impl::advance,   Impl::interrupt, Impl::read_fifo, Impl::gif_path,
          Impl::reset_gif, Impl::quiescent, Impl::drain};
}
void Transport::bind_wakeup(void *p, void (*f)(void *)) {
  impl_->wake_owner = p;
  impl_->wake = f;
}
Result<void> Transport::pump(Core &core) {
  auto &s = *impl_;
  const auto publish_reply = [&] {
    if (!s.pending_reply)
      return true;
    if (!s.replies.try_push(*s.pending_reply))
      return false;
    s.pending_reply.reset();
    s.condition.notify_all();
    s.notify_reply();
    return true;
  };
  const bool published = publish_reply();
  if (s.backend_error)
    return failure(*s.backend_error);
  if (!published)
    return {};
  Command c;
  // Bound each main-thread visit so SDL events and cancellation cannot starve.
  unsigned n = 0;
  for (; n < 256 && s.commands.try_pop(c); ++n) {
    bool ok = true;
    std::uint32_t read_size = 0, available = 0;
    if (c.kind == 1)
      ok = core.write(c.address, c.value);
    else if (c.kind == 2) {
      const auto start = c.offset % payload_capacity,
                 first =
                     std::min<std::size_t>(c.size, payload_capacity - start);
      // Each fragment ends on a quadword boundary, including ring wrap.
      ok = core.gif(c.address, {s.payload.get() + start, first});
      if (ok && first < c.size)
        ok = core.gif(c.address, {s.payload.get(), c.size - first});
    } else if (c.kind == 5) {
      core.reset_gif();
    } else if (c.kind == 4) {
      read_size = c.value;
      ok = read_size <= s.reverse_payload.size() &&
           core.read_fifo(std::span(s.reverse_payload).first(read_size));
      available = core.readable_bytes();
    } else if (c.kind == 3) {
      ok = core.present(c.value);
      if (ok)
        s.presentations.fetch_add(1, std::memory_order_release);
    } else if (c.kind == 6) {
      ok = core.finish();
    }
    // Replies (including pause drain) must not acknowledge geometry that is
    // still only in a CPU batch. Preserve submission/fence policy unchanged.
    const bool recorded = core.flush_draws();
    ok = ok && recorded;
    s.consumed = c.offset + c.size;
    if (!ok) {
      s.failed.store(true, std::memory_order_release);
      s.backend_error = Error{
          {},
          core.error().empty() ? "GS backend operation failed" : core.error()};
    }
    s.pending_reply =
        Reply{c.sequence, s.consumed, core.signal_label(), core.take_events(),
              !ok,        read_size,  available,           c.kind == 4};
    const bool published = publish_reply();
    if (!ok)
      return failure(*s.backend_error);
    if (!published)
      return {};
    // A presentation may wait for the host display. Give SDL another event
    // turn before presenting the next queued field, even during a backlog.
    if (c.kind == 3) {
      // A coalesced host wake may cover the whole backlog. Preserve the
      // bounded SDL turn without making the next batch wait for a timeout.
      if (s.wake)
        s.wake(s.wake_owner);
      return {};
    }
  }
  if (n == 256 && s.wake)
    s.wake(s.wake_owner);
  return {};
}
void Transport::cancel() noexcept {
  impl_->stopped.store(true, std::memory_order_release);
  impl_->condition.notify_all();
  impl_->notify_reply();
}
std::uint64_t Transport::presented() const noexcept {
  return impl_->presentations.load(std::memory_order_acquire);
}
} // namespace reemotion::gs
