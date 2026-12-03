#pragma once
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>
namespace reemotion::support::file_io {
// Serialize cooperating content-addressed writers/cleanup without lock files.
class DirectoryLock {
  int fd_ = -1;
  explicit DirectoryLock(int fd) : fd_(fd) {}

public:
  DirectoryLock(const DirectoryLock &) = delete;
  DirectoryLock &operator=(const DirectoryLock &) = delete;
  DirectoryLock(DirectoryLock &&) noexcept;
  ~DirectoryLock();
  static Result<DirectoryLock> acquire(const std::filesystem::path &);
};
bool aliases(const std::filesystem::path &a, const std::filesystem::path &b);
Result<std::vector<std::byte>> read(const std::filesystem::path &path);
// Publish through a sibling temporary file; failure does not publish partial
// bytes.
Result<void> publish(const std::filesystem::path &path,
                     std::span<const std::byte> bytes);
} // namespace reemotion::support::file_io
