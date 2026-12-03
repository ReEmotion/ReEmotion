#pragma once
#include "reemotion/support/memory_hash.hpp"
#include "reemotion/support/result.hpp"
#include <optional>
#include <span>
#include <vector>

namespace reemotion::support {
inline constexpr std::uint32_t ee_capture_max_records = 255;
inline constexpr std::uint32_t ee_capture_max_block_bytes = 4096;
inline constexpr std::uint32_t ee_capture_max_bytes =
    ee_capture_max_records * ee_capture_max_block_bytes;
struct EeCapturedCode {
  std::uint32_t pc{}, stage{}, bank{}, offset{};
  MemoryHash128 hash;
  std::uint64_t retired_entries{};
  std::vector<std::byte> bytes;
};
// Independent offline evidence, never a product host-package/guest ABI section.
// Every record owns one snapshot and a reached entry; records need not coexist.
struct EeCodeCapture {
  std::uint64_t mapping_identity{};
  std::uint32_t semantic_profile = 1, timing_profile = 1;
  bool truncated{};
  std::vector<EeCapturedCode> records;
  std::uint32_t startup_entry{};
  std::optional<MemoryHash128> elf_hash;
};
// One content-addressed .ee file: shared source bytes and independent origins.
inline constexpr std::uint32_t ee_code_max_origins = 4096;
struct EeCodeOrigin {
  std::uint64_t mapping_identity{};
  std::uint32_t semantic_profile = 1, timing_profile = 1;
  std::uint32_t startup_entry{};
  std::optional<MemoryHash128> elf_hash;
  std::uint32_t pc{}, stage{}, bank{}, offset{};
  std::uint64_t retired_entries{};
  bool truncated{};
};
struct EeCodeFile {
  MemoryHash128 hash;
  std::vector<std::byte> bytes;
  std::vector<EeCodeOrigin> origins;
};
bool same_ee_code_origin(const EeCodeOrigin &, const EeCodeOrigin &) noexcept;
EeCodeOrigin ee_code_origin(const EeCodeCapture &, const EeCapturedCode &);
EeCodeCapture ee_code_capture(const EeCodeFile &, const EeCodeOrigin &);
bool is_ee_code_file(std::span<const std::byte>) noexcept;
Result<std::vector<std::byte>> encode_ee_code_file(const EeCodeFile &);
Result<EeCodeFile> parse_ee_code_file(std::span<const std::byte>);
bool is_ee_code_capture(std::span<const std::byte>) noexcept;
Result<std::vector<std::byte>> encode_ee_code_capture(const EeCodeCapture &);
Result<EeCodeCapture> parse_ee_code_capture(std::span<const std::byte>);
} // namespace reemotion::support
