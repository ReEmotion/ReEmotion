#pragma once
#include "reemotion/support/mpsc_ring_buffer.hpp"

namespace reemotion::support {
// Test-only access to idle counters and the two halves of publication. No
// production callbacks, timing hooks or public reset operation are needed.
struct MpscRingBufferTestAccess {
  template <typename T, std::size_t N>
  static bool reserve(MpscRingBuffer<T, N> &q, std::uint64_t &position) {
    return q.try_reserve(position);
  }
  template <typename T, std::size_t N>
  static void publish(MpscRingBuffer<T, N> &q, std::uint64_t position,
                      const T &value) {
    q.publish(position, value);
  }
  template <typename T, std::size_t N>
  static void initialize_idle(MpscRingBuffer<T, N> &q, std::uint64_t base) {
    q.producer_.store(base, std::memory_order_relaxed);
    q.consumer_ = base;
    for (std::uint64_t i = 0; i < N; ++i)
      q.slots_[i].sequence.store(base + ((i - (base & (N - 1))) & (N - 1)),
                                 std::memory_order_relaxed);
  }
};
} // namespace reemotion::support
