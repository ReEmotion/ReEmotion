#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace reemotion::support {
enum class MemoryHashBackend : std::uint32_t { unavailable, gxhash128 };
struct MemoryHash128 {
  std::uint64_t low64{}, high64{};
  bool operator==(const MemoryHash128 &) const = default;
};
// Process-local GxHash 4/seed0 fingerprints, never serialized. Code identity
// combines the exact source length and both hash halves. Requires the gxhash128
// backend; Runtime checks host AES support before accepting execution.
std::string memory_hash_name(const MemoryHash128 &);
[[nodiscard]] MemoryHashBackend memory_hash_backend() noexcept;
[[nodiscard]] MemoryHash128 memory_hash(std::span<const std::byte>) noexcept;
} // namespace reemotion::support
