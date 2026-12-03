#pragma once
#include "reemotion/support/iso_image.hpp"
#include "reemotion/support/result.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace reemotion::runtime {
struct HostFileRead {
  std::int32_t result{};
  std::vector<std::byte> bytes;
};
// Descriptor-relative filesystem rooted in the existing configured directory.
// No directory/image is created during initialization. Symlinks are rejected
// at every component, including the final file, rather than checked then
// opened. Optional ISO media supplies independent read-only cdrom0: handles.
class HostFileSystem {
public:
  explicit HostFileSystem(const std::filesystem::path &root,
                          std::shared_ptr<const support::IsoImage> disc = {});
  ~HostFileSystem();
  HostFileSystem(const HostFileSystem &) = delete;
  HostFileSystem &operator=(const HostFileSystem &) = delete;
  std::int32_t open(std::string_view, std::uint32_t flags,
                    std::uint32_t mode = 0666);
  std::int32_t close(std::int32_t);
  HostFileRead read(std::int32_t, std::uint32_t);
  std::int32_t write(std::int32_t, std::span<const std::byte>);
  std::int64_t seek(std::int32_t, std::int64_t, std::uint32_t);
  std::int32_t mkdir(std::string_view, std::uint32_t mode = 0777);
  std::int32_t remove(std::string_view, bool directory = false);
  HostFileRead stat(std::string_view, bool extended = false);
  std::int32_t dopen(std::string_view);
  HostFileRead dread(std::int32_t, bool extended = false);
  void reset();
  struct Impl;

private:
  std::unique_ptr<Impl> impl_;
};
} // namespace reemotion::runtime
