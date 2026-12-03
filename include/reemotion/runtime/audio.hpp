#pragma once
#include "reemotion/support/spsc_ring_buffer.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <span>
namespace reemotion::runtime {
// Single EE/IOP producer, single host consumer; no guest memory or handles.
class AudioBuffer {
public:
  struct Block {
    std::array<std::int16_t, 512> samples{};
    std::uint32_t frames{}, generation{};
  };
  void reset() noexcept { generation_.fetch_add(1, std::memory_order_release); }
  // Does not discard queued samples or alter the single-consumer cursor.
  // Pause synchronizes the finite in-flight consumer copy. Never call from
  // inside read_available(); the callback does not depend on the producer.
  void set_paused(bool paused) noexcept {
    paused_.store(paused, std::memory_order_seq_cst);
    if (paused)
      while (reading_.load(std::memory_order_seq_cst))
        reading_.wait(true, std::memory_order_acquire);
  }
  bool push(std::span<const std::int16_t> samples) noexcept {
    if (samples.size() > 512 || samples.size() % 2)
      return false;
    Block b;
    b.frames = samples.size() / 2;
    b.generation = generation_.load(std::memory_order_acquire);
    std::copy(samples.begin(), samples.end(), b.samples.begin());
    return blocks_.try_push(b);
  }
  void read(std::span<std::int16_t> out) noexcept {
    std::fill(out.begin(), out.end(), 0);
    (void)read_available(out);
  }
  // Same single consumer as read(). Offline captures can distinguish actual
  // published samples from callback underrun zeros; never use both consumers.
  std::size_t read_available(std::span<std::int16_t> out) noexcept {
    if (paused_.load(std::memory_order_acquire))
      return 0;
    // Sequential ordering pairs registration with the pause flag: either the
    // pauser sees an active read, or this read sees pause before touching PCM.
    reading_.store(true, std::memory_order_seq_cst);
    struct ReadScope {
      std::atomic<bool> &reading;
      ~ReadScope() {
        reading.store(false, std::memory_order_release);
        reading.notify_all();
      }
    } scope{reading_};
    if (paused_.load(std::memory_order_seq_cst))
      return 0;
    std::size_t n{};
    while (n < out.size()) {
      const auto generation = generation_.load(std::memory_order_acquire);
      if (current_.generation != generation)
        cursor_ = current_.frames * 2;
      if (cursor_ == current_.frames * 2) {
        if (!blocks_.try_pop(current_))
          return n;
        cursor_ = 0;
        if (current_.generation != generation) {
          cursor_ = current_.frames * 2;
          continue;
        }
      }
      const auto count =
          std::min(out.size() - n, std::size_t(current_.frames * 2 - cursor_));
      std::copy_n(current_.samples.begin() + cursor_, count, out.begin() + n);
      cursor_ += count;
      n += count;
    }
    return n;
  }

private:
  support::SpscRingBuffer<Block, 32> blocks_;
  std::atomic<std::uint32_t> generation_{};
  std::atomic<bool> paused_{};
  std::atomic<bool> reading_{};
  Block current_{}; // Consumer only.
  std::size_t cursor_{};
};
} // namespace reemotion::runtime
