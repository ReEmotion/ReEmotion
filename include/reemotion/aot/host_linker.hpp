#pragma once
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
namespace reemotion::aot {
enum class LinkErrorKind {
  malformed,
  bounds,
  unsupported,
  symbol,
  relocation,
  resource_limit
};
struct LinkError {
  LinkErrorKind kind;
  std::uint64_t offset;
  std::string symbol, message;
};
inline constexpr std::size_t max_host_file_bytes = 256U * 1024U * 1024U;
// Unoptimized inspection objects legitimately contain many helper references.
// Bound their count by the ELF64 RELA wire size and the existing file budget,
// rather than imposing a smaller, unrelated limit on valid object sets.
inline constexpr std::size_t max_host_relocations = max_host_file_bytes / 24U;
inline constexpr std::uint32_t package_protocol = 0x001d0003;
inline constexpr std::uint32_t package_note_type = 0x52454d01;
inline constexpr std::uint32_t package_manifest_bytes = 248,
                               package_import_bytes = 64;
[[nodiscard]] const char *link_error_name(LinkErrorKind) noexcept;
// Container3.29, EE signature17/Machine5, VU9/25 and relocatable IOP native
// modules.
[[nodiscard]] Result<std::vector<std::byte>, LinkError>
    link_single_object(std::span<const std::byte>);
// Ordered ET_REL inputs; local symbol identities remain object-scoped.
[[nodiscard]] Result<std::vector<std::byte>, LinkError>
    link_objects(std::span<const std::span<const std::byte>>);
// Relocatable normalization used by the single-object inspection API.
[[nodiscard]] Result<std::vector<std::byte>, LinkError>
    merge_relocatable_objects(std::span<const std::span<const std::byte>>);
} // namespace reemotion::aot
