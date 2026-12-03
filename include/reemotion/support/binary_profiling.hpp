#pragma once
#include "reemotion/support/result.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace reemotion::profiling {
enum class RecordType : std::uint32_t {
  access = 1,
  clock = 2,
  metric = 3,
  aot_row = 4,
  aot_cpu = 5,
  diagnostic = 6,
  configuration = 7,
  access_address = 8,
  // flags: 0 begin, 1 end, 2 instantaneous point. sequence pairs spans.
  // values: CLOCK_MONOTONIC ns, thread CPU ns, latest virtual anchor ns.
  point = 9,
  gs = 10
};
// Encoded explicitly as 64 little-endian bytes, never as a native struct dump.
struct BinaryRecord {
  RecordType type{};
  std::uint16_t kind{}, width{};
  std::uint32_t site{}, flags{};
  std::uint64_t stream{}, sequence{}, identity{}, value0{}, value1{}, value2{};
};
struct BinaryOptions {
  std::filesystem::path path;
  // Compressed on-disk limit; the streaming writer keeps fixed-size buffers.
  std::uint64_t max_bytes = UINT64_C(1) << 30;
  std::uint64_t start_virtual_ns{}, end_virtual_ns = UINT64_MAX;
  bool access_coverage = false;
  // Category selection is not sampling: every point of each selected kind is
  // recorded.
  std::uint64_t point_kinds = UINT64_MAX;
};
class BinarySession {
public:
  struct Impl;
  [[nodiscard]] static Result<std::unique_ptr<BinarySession>>
  create(const BinaryOptions &);
  ~BinarySession();
  BinarySession(const BinarySession &) = delete;
  BinarySession &operator=(const BinarySession &) = delete;
  [[nodiscard]] Result<void> finish();

private:
  explicit BinarySession(std::unique_ptr<Impl>);
  std::unique_ptr<Impl> impl_;
};
// Thread-safe atomic request. The next append/poll applies a transition on the
// writer: lazy open on enable; flush/finalize/close on disable. Re-enable opens
// path-stem-2.extension, then -3, etc.; files carry their own LZ4 dictionary.
void set_capture_enabled(bool) noexcept;
bool capture_enabled() noexcept;
std::uint64_t capture_generation() noexcept;
void poll_capture();
// Append records; fixed blocks, dictionary, compression and file lifecycle
// belong to the writer. No caller buffer can leak across capture generations.
void publish_binary(std::span<const BinaryRecord>,
                    std::uint64_t generation = 0);
bool binary_active();
bool binary_window(std::uint64_t virtual_ns);
struct CaptureWindow {
  std::uint64_t start{}, end = UINT64_MAX, point_kinds = UINT64_MAX;
};
CaptureWindow binary_window_bounds();
} // namespace reemotion::profiling
