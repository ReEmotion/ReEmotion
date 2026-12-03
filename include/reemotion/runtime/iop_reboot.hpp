#pragma once
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace reemotion::runtime {
inline constexpr std::uint32_t iop_reboot_max_bytes = 16 * 1024 * 1024;
struct IopRebootFile {
  std::string name;
  std::uint32_t offset{}, bytes{}, extinfo_offset{}, extinfo_bytes{};
};
// Offsets borrow the caller's image. Parsing never installs or starts modules.
struct IopRebootImage {
  std::vector<IopRebootFile> files;
  std::uint32_t version{}; // Content evidence only; zero means not established.
};
enum class IopBootProvider : std::uint32_t { hle, guest };
struct IopBootComponent {
  std::string name;
  IopBootProvider provider{};
  std::uint32_t module{};
};
struct IopBootInfo {
  std::uint64_t generation{};
  std::string image_path;
  std::uint32_t image_version{};
  bool completed{};
  std::vector<IopBootComponent> components;
};
Result<IopRebootImage> parse_iop_reboot(std::span<const std::byte>);
// Empty reset arguments select the existing default HLE boot. Otherwise accept
// the SDK's explicit rom0:UDNL followed by one image path, without shell
// syntax.
Result<std::string> iop_reboot_path(std::span<const std::byte>);
} // namespace reemotion::runtime
