#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace reemotion::support {
// Single producer / single consumer mailbox. Intermediate publications may be
// replaced. Each read returns a whole snapshot, never an event history.
// Construct before starting either endpoint; destroy after both have stopped.
template <typename T> class LatestSnapshot {
  static_assert(std::is_trivially_copyable_v<T> &&
                std::is_trivially_destructible_v<T>);
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
  static constexpr std::uint32_t dirty = 4, index_mask = 3;
  struct alignas(64) Slot {
    std::array<std::byte, sizeof(T)> bytes;
  };
  std::array<Slot, 3> slots_;
  alignas(64) std::uint32_t back_ = 0;  // Producer-owned.
  alignas(64) std::uint32_t front_ = 1; // Consumer-owned.
  alignas(64) std::atomic<std::uint32_t> middle_{2};

  bool acquire_latest() noexcept {
    if (!(middle_.load(std::memory_order_acquire) & dirty))
      return false;
    // Hand back the previous front before taking the latest publication.
    // The producer cannot obtain the front until the consumer exchanges again.
    front_ = middle_.exchange(front_, std::memory_order_acq_rel) & index_mask;
    return true;
  }

public:
  explicit LatestSnapshot(const T &initial = T{}) noexcept {
    for (auto &slot : slots_)
      std::memcpy(slot.bytes.data(), &initial, sizeof(T));
  }
  LatestSnapshot(const LatestSnapshot &) = delete;
  LatestSnapshot &operator=(const LatestSnapshot &) = delete;

  void publish(const T &value) noexcept {
    std::memcpy(slots_[back_].bytes.data(), &value, sizeof(T));
    // Release our new bytes; acquire exclusive ownership of the old middle.
    back_ =
        middle_.exchange(back_ | dirty, std::memory_order_acq_rel) & index_mask;
  }
  [[nodiscard]] T read_latest() noexcept {
    (void)acquire_latest();
    return std::bit_cast<T>(slots_[front_].bytes);
  }
  // Consumer only. Copy a publication not yet acquired by either read method.
  // False leaves output unchanged, including before the first publish.
  // Initialize derived caches from the constructor's initial value.
  [[nodiscard]] bool try_read_latest(T &output) noexcept {
    if (!acquire_latest())
      return false;
    std::memcpy(&output, slots_[front_].bytes.data(), sizeof(T));
    return true;
  }
};
} // namespace reemotion::support
