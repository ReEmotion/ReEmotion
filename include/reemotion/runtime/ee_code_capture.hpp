#pragma once
#include "reemotion/support/ee_code_capture.hpp"
#include <filesystem>

namespace reemotion::runtime {
struct EeCodeCaptureOptions {
  std::filesystem::path directory;
  std::uint32_t max_records = support::ee_capture_max_records;
  std::uint32_t max_bytes = support::ee_capture_max_bytes;
  std::uint32_t block_bytes = support::ee_capture_max_block_bytes;
};
struct EeCodeCaptureStats {
  std::uint32_t records{}, bytes{};
  bool truncated{};
  std::filesystem::path directory;
  std::vector<std::filesystem::path> paths;
};
} // namespace reemotion::runtime
