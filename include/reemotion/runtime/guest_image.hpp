#pragma once
#include "reemotion/runtime/static_mapping.hpp"
#include "reemotion/support/memory_hash.hpp"
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace reemotion::runtime {
inline constexpr std::size_t guest_header_bytes = 144;
inline constexpr std::size_t guest_region_bytes = 40;
inline constexpr std::size_t guest_dependency_bytes = 16;
struct GuestRegion {
  std::uint32_t guest_start{}, physical_address{}, memory_size{}, byte_count{};
  std::uint64_t image_offset{};
  std::uint32_t flags{}, alignment = 1;
};
struct GuestDependency {
  std::uint32_t guest_start{}, byte_count{}, crc32c{};
};
// A proved thread/callback startup root at one mapping stage; never a host
// pointer. The execution owner determines the invocation kind.
struct GuestThreadEntry {
  std::uint32_t pc{}, stage{};
  bool operator==(const GuestThreadEntry &) const = default;
};
// Payload borrows the encoded description. Parsed tables are owned, but payload
// must not outlive its input or the HostPackage mapping that supplies it.
struct GuestImage {
  std::uint32_t id = 1, entry_pc{}, semantic_profile_id = 1,
                timing_profile_id = 1;
  std::uint64_t required_features{};
  std::span<const std::byte> bytes;
  std::vector<GuestRegion> regions;
  std::vector<GuestDependency> dependencies;
  StaticMappingPlan mapping;
  std::vector<GuestThreadEntry> thread_entries;
  std::optional<support::MemoryHash128> elf_hash;
};
struct GuestImageError {
  std::uint64_t offset{};
  std::string message;
};
[[nodiscard]] std::uint32_t guest_crc32c(std::span<const std::byte>) noexcept;
[[nodiscard]] Result<GuestImage, GuestImageError>
    parse_guest_image(std::span<const std::byte>);
[[nodiscard]] Result<std::vector<std::byte>, GuestImageError>
encode_guest_image(const GuestImage &);
} // namespace reemotion::runtime
