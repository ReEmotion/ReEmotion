#pragma once

#include "reemotion/support/result.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace reemotion::aot {

inline constexpr std::size_t max_elf_file_bytes = 256U * 1024U * 1024U;

enum class ElfErrorKind {
  io,
  invalid_format,
  unsupported,
  bounds,
  resource_limit
};

struct ElfError {
  ElfErrorKind kind;
  std::uint64_t offset;
  std::string message;
};

[[nodiscard]] const char *elf_error_name(ElfErrorKind kind) noexcept;

struct ElfHeader {
  std::uint8_t os_abi{}, abi_version{};
  std::uint16_t type{}, machine{};
  std::uint32_t version{}, entry{}, program_offset{}, section_offset{}, flags{};
  std::uint16_t header_size{}, program_entry_size{}, program_count{};
  std::uint16_t section_entry_size{}, section_count{}, section_name_index{};
};

struct ElfProgramHeader {
  std::uint32_t type{}, offset{}, virtual_address{}, physical_address{};
  std::uint32_t file_size{}, memory_size{}, flags{}, alignment{};

  // Only PT_LOAD specifies initialization plus a zero-filled tail.
  [[nodiscard]] std::uint32_t zero_fill_bytes() const noexcept {
    return type == 1 ? memory_size - file_size : 0;
  }
};

struct ElfSectionHeader {
  std::uint32_t name_offset{}, type{}, flags{}, address{}, offset{}, size{};
  std::uint32_t link{}, info{}, alignment{}, entry_size{};
  std::string name;
};

struct ElfCodeCandidate {
  std::uint32_t section_index{}, program_index{}, guest_address{}, offset{},
      size{};
};

// Owns the bytes. Returned spans remain valid until this image is moved,
// assigned or destroyed. Code candidates still require instruction/data
// lifting.
class Ps2Elf {
public:
  [[nodiscard]] const ElfHeader &header() const noexcept { return header_; }
  [[nodiscard]] std::span<const ElfProgramHeader> programs() const noexcept {
    return programs_;
  }
  [[nodiscard]] std::span<const ElfSectionHeader> sections() const noexcept {
    return sections_;
  }
  [[nodiscard]] std::span<const ElfCodeCandidate>
  code_candidates() const noexcept {
    return code_;
  }
  [[nodiscard]] bool code_classification_available() const noexcept {
    return !code_.empty();
  }
  [[nodiscard]] std::span<const std::byte> file_bytes() const noexcept {
    return bytes_;
  }
  [[nodiscard]] Result<std::span<const std::byte>, ElfError>
  program_data(std::size_t index) const;
  // SHT_NULL and SHT_NOBITS have no file payload.
  [[nodiscard]] Result<std::span<const std::byte>, ElfError>
  section_data(std::size_t index) const;

private:
  friend struct ElfParser;
  ElfHeader header_;
  std::vector<ElfProgramHeader> programs_;
  std::vector<ElfSectionHeader> sections_;
  std::vector<ElfCodeCandidate> code_;
  std::vector<std::byte> bytes_;
};

using Ps2ElfResult = Result<Ps2Elf, ElfError>;

[[nodiscard]] Ps2ElfResult parse_ps2_elf(std::vector<std::byte> bytes);
[[nodiscard]] Ps2ElfResult read_ps2_elf(const std::filesystem::path &path);

} // namespace reemotion::aot
