#pragma once
#include "reemotion/support/result.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace reemotion::support {
struct IsoEntry {
  std::uint32_t lsn{}, size{};
  bool directory{};
  std::string name;
};
// Read-only 2048-byte ISO9660 media. One execution owner may query/read it;
// shared ownership supplies lifetime, not concurrent access. No guest memory
// or extraction directory is retained. Reads are bounded to 1 MiB per call.
class IsoImage {
public:
  static Result<std::shared_ptr<const IsoImage>>
  open(const std::filesystem::path &);
  ~IsoImage();
  Result<IsoEntry> find(std::string_view) const;
  Result<std::vector<IsoEntry>> list(std::string_view directory) const;
  Result<std::vector<std::byte>> read_sectors(std::uint32_t lsn,
                                              std::uint32_t count) const;
  Result<std::vector<std::byte>>
  read_file(const IsoEntry &, std::uint64_t offset, std::uint32_t bytes) const;
  std::uint32_t sectors() const noexcept;
  struct Impl;

private:
  explicit IsoImage(std::unique_ptr<Impl>);
  std::unique_ptr<Impl> impl_;
};
} // namespace reemotion::support
