#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace reemotion::runtime {
// Owner-local capabilities. Only copied request/reply records cross threads.
enum class GifOperation : std::uint32_t {
  path1 = 1,
  path2 = 2,
  direct_hl = 4,
  mask3,
  wait12,
  wait_all
};
struct GifProgress {
  std::uint32_t status{}, consumed{};
  bool complete{};
};
struct GifInputPort {
  void *owner{};
  GifProgress (*transfer)(void *, GifOperation, std::uint32_t,
                          std::span<const std::byte>){};
  void (*cancel_request)(void *){};
};
// EE-owned packet arbitration, independent of GS rendering. Callers retain
// unconsumed bytes. EOP ends ownership; only PATH3 IMAGE+IMT can be
// interrupted.
class GifPaths {
  struct Path {
    std::uint32_t remaining{}, flag{};
    bool packet{}, eop{}, queued{};
  };
  std::array<Path, 3> paths_{};
  std::uint32_t active_{}, mode_{}, control_{};
  bool mask3_{}, interrupted_{}, reverse_{}, failed_{};
  void *owner_{};
  bool (*send_)(void *, std::uint32_t, std::span<const std::byte>){};

public:
  void bind(void *owner,
            bool (*send)(void *, std::uint32_t, std::span<const std::byte>)) {
    owner_ = owner;
    send_ = send;
  }
  GifProgress transfer(GifOperation, std::uint32_t value,
                       std::span<const std::byte>);
  GifProgress consume(std::uint32_t path, std::span<const std::byte>,
                      bool high_latency = false);
  void request(std::uint32_t path, bool pending) {
    paths_[path - 1].queued = pending;
  }
  void cancel_request() { paths_[0].queued = paths_[1].queued = false; }
  std::uint32_t write(std::uint32_t address, std::uint32_t value);
  std::uint32_t read(std::uint32_t address, std::uint32_t &value) const;
  void reset() noexcept;
  void reset_streams() noexcept;
  void reverse(bool value) noexcept { reverse_ = value; }
  bool pending() const noexcept;
};
} // namespace reemotion::runtime
