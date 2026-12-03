#pragma once
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace reemotion::runtime {
// Copyable protocol state for SIO2 validation; backing owns one locked file.
class IopMemoryCard {
  struct Image;
  std::shared_ptr<Image> image_;
  std::uint32_t cursor_{};
  std::uint8_t terminator_ = 0x55;

public:
  static constexpr std::uint32_t pages = 16384, page_bytes = 528;
  static constexpr std::uint32_t image_bytes = pages * page_bytes;
  static Result<IopMemoryCard> open(const std::filesystem::path &);
  bool connected() const { return bool(image_); }
  void reset() {
    cursor_ = 0;
    terminator_ = 0x55;
  }
  std::uint32_t exchange(std::span<const std::byte>, std::span<std::byte>,
                         bool validate_only = false);
};
} // namespace reemotion::runtime
