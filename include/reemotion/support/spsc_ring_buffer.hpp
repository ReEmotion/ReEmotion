#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace reemotion::support {
// Exactly one producer and one consumer own their respective endpoint for the
// active lifetime. Destroy only after both stop; there is no concurrent reset.
// Payloads must be self-contained values or externally managed handles.
template <typename T, std::size_t Capacity> class SpscRingBuffer {
  static_assert(std::is_trivially_copyable_v<T> &&
                std::is_trivially_destructible_v<T>);
  static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>);
  static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0);
  static_assert(Capacity <= std::numeric_limits<std::uint64_t>::max() / 2);
  static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

  struct alignas(64) Endpoint {
    std::uint64_t next{}, cached_peer{};
    std::atomic<std::uint64_t> published{0};
  };
  Endpoint producer_, consumer_;
  // Raw storage avoids imposing constructors/assignment on trivial messages.
  alignas(64) std::array<std::array<std::byte, sizeof(T)>, Capacity> slots_{};

public:
  SpscRingBuffer() = default;
  SpscRingBuffer(const SpscRingBuffer &) = delete;
  SpscRingBuffer &operator=(const SpscRingBuffer &) = delete;
  [[nodiscard]] static constexpr std::size_t capacity() noexcept {
    return Capacity;
  }
  // Producer-only observation; excludes values already copied by consumer.
  [[nodiscard]] std::size_t producer_size() const noexcept {
    return producer_.next - consumer_.published.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool try_push(const T &value) noexcept {
    auto &p = producer_;
    if (p.next - p.cached_peer == Capacity) {
      p.cached_peer = consumer_.published.load(std::memory_order_acquire);
      if (p.next - p.cached_peer == Capacity)
        return false;
    }
    std::memcpy(slots_[p.next & (Capacity - 1)].data(), &value, sizeof(T));
    // Publish initialized bytes; the consumer releases the slot after copying.
    p.published.store(++p.next, std::memory_order_release);
    return true;
  }
  [[nodiscard]] bool try_pop(T &value) noexcept {
    auto &c = consumer_;
    if (c.next == c.cached_peer) {
      c.cached_peer = producer_.published.load(std::memory_order_acquire);
      if (c.next == c.cached_peer)
        return false;
    }
    std::memcpy(&value, slots_[c.next & (Capacity - 1)].data(), sizeof(T));
    c.published.store(++c.next, std::memory_order_release);
    return true;
  }
};
} // namespace reemotion::support
