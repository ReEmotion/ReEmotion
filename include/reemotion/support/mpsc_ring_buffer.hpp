#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace reemotion::support {
struct MpscRingBufferTestAccess;

// Multiple producers, exactly one consumer. Reservation order is FIFO: an
// unpublished head prevents consumption of later published slots. No mutex,
// allocation or sleeping; this is NOT a strict lock-free progress guarantee.
// Messages own their values or carry externally managed handles. Start after
// construction; finish all operations before destruction. No concurrent reset.
template <typename T, std::size_t Capacity> class MpscRingBuffer {
  static_assert(std::is_trivially_copyable_v<T> &&
                std::is_trivially_destructible_v<T>);
  static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>);
  static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0);
  static_assert(Capacity <= std::numeric_limits<std::uint64_t>::max() / 2);
  static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

  struct Slot {
    std::atomic<std::uint64_t> sequence{0};
    std::array<std::byte, sizeof(T)> bytes;
  };
  alignas(64) std::atomic<std::uint64_t> producer_{0};
  alignas(64) std::uint64_t consumer_ = 0;
  std::array<Slot, Capacity> slots_;
  friend struct MpscRingBufferTestAccess;

  bool try_reserve(std::uint64_t &position) noexcept {
    position = producer_.load(std::memory_order_relaxed);
    for (;;) {
      const auto sequence = slots_[position & (Capacity - 1)].sequence.load(
          std::memory_order_acquire);
      if (sequence == position) {
        if (producer_.compare_exchange_weak(position, position + 1,
                                            std::memory_order_relaxed,
                                            std::memory_order_relaxed))
          return true;
      } else if ((sequence - position) & (UINT64_C(1) << 63)) {
        // Modular distance: this slot still belongs to the preceding cycle.
        // Never convert the subtraction to signed or overflow a signed count.
        return false;
      } else {
        position = producer_.load(std::memory_order_relaxed);
      }
    }
  }
  void publish(std::uint64_t position, const T &value) noexcept {
    auto &slot = slots_[position & (Capacity - 1)];
    std::memcpy(slot.bytes.data(), &value, sizeof(T));
    slot.sequence.store(position + 1, std::memory_order_release);
  }

public:
  MpscRingBuffer() noexcept {
    for (std::uint64_t i = 0; i < Capacity; ++i)
      slots_[i].sequence.store(i, std::memory_order_relaxed);
  }
  MpscRingBuffer(const MpscRingBuffer &) = delete;
  MpscRingBuffer &operator=(const MpscRingBuffer &) = delete;
  [[nodiscard]] static constexpr std::size_t capacity() noexcept {
    return Capacity;
  }
  // False means no slot was reserved; success always finishes publication.
  [[nodiscard]] bool try_push(const T &value) noexcept {
    std::uint64_t position;
    if (!try_reserve(position))
      return false;
    publish(position, value);
    return true;
  }
  // False means no readable head, including a reserved but unpublished head;
  // it does not assert that no later send has completed. Output is unchanged.
  [[nodiscard]] bool try_pop(T &value) noexcept {
    auto &slot = slots_[consumer_ & (Capacity - 1)];
    if (slot.sequence.load(std::memory_order_acquire) != consumer_ + 1)
      return false;
    std::memcpy(&value, slot.bytes.data(), sizeof(T));
    slot.sequence.store(consumer_ + Capacity, std::memory_order_release);
    ++consumer_;
    return true;
  }
};
} // namespace reemotion::support
