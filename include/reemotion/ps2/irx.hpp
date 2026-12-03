#pragma once
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace reemotion::iop {
inline constexpr std::uint32_t ram_bytes = 2 * 1024 * 1024;
struct IrxSegment {
  std::uint32_t address{}, memory{}, flags{};
  std::vector<std::byte> bytes;
};
struct IrxRelocation {
  std::uint32_t offset{}, type{}, pair{};
};
struct IrxImage {
  std::string name;
  std::uint16_t version{};
  std::uint32_t entry{}, gp{}, memory{}, alignment = 16;
  std::vector<IrxSegment> segments;
  std::vector<IrxRelocation> relocations;
  std::vector<std::byte> source;
};
struct IrxLibrary {
  std::string name;
  std::uint16_t version{};
  std::uint32_t address{};
  // Imports: gate addresses and ordinals. Exports: guest function addresses.
  std::vector<std::uint32_t> functions, ordinals;
};
struct InstalledIrx {
  std::uint32_t base{}, entry{}, gp{}, memory{};
  std::vector<IrxLibrary> imports, exports;
};
[[nodiscard]] Result<IrxImage> parse_irx(std::span<const std::byte>);
// Validate/relocate in private storage before modifying caller-owned RAM.
[[nodiscard]] Result<InstalledIrx>
install_irx(const IrxImage &, std::span<std::byte> ram, std::uint32_t base);
} // namespace reemotion::iop
