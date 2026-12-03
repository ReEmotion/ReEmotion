#pragma once
#include "reemotion/ir/ps2_ir.hpp"
#include <optional>

namespace reemotion::aot {
inline constexpr std::uint32_t ee_program_max_images = 4096;
// Offline collection only. The first image supplies startup installation;
// later images describe expected future contents, never additional installs.
struct EeImage {
  std::string name;
  ir::Module module;
};
struct EeDiscoveryBoundary {
  std::uint32_t image{}, pc{};
  std::string message;
};
struct EeProgram {
  std::vector<EeImage> images;
  std::vector<EeDiscoveryBoundary> boundaries;
};
struct EeOverlayInput {
  std::filesystem::path path;
  // Required for raw files. ELF/MWo3 inputs carry their load addresses.
  std::optional<std::uint32_t> load_address;
  std::vector<std::uint32_t> entries;
};
struct EeProgramOptions {
  bool iso = false;
  std::vector<EeOverlayInput> overlays;
  std::uint32_t analysis_steps = 1048576;
  std::vector<std::filesystem::path> code_captures;
};
// Bounded, entry-driven discovery. Roots are evidence supplied by ELF symbols,
// a format's executable entry contract, or explicit user selection.
// Decodability alone never promotes an asset to code. Unknown targets remain
// boundaries.
Result<EeImage, ir::IrError>
discover_ee_image(ir::SourceImage, std::span<const std::uint32_t> roots,
                  const ir::ProfileBindings &, std::string name,
                  std::vector<EeDiscoveryBoundary> &, std::uint32_t steps);
Result<EeProgram, ir::IrError> read_ee_program(const std::filesystem::path &,
                                               const EeProgramOptions & = {});
Result<std::vector<std::filesystem::path>>
find_ee_code_captures(const std::filesystem::path &runtime_directory,
                      support::MemoryHash128 elf_hash);
Result<std::uint32_t, ir::IrError>
append_ee_code_captures(EeProgram &, std::span<const std::filesystem::path>,
                        std::uint32_t analysis_steps = 1048576,
                        bool skip_foreign = false);
// Collection encoding embeds independently verified standalone PS2 IR modules;
// this is an offline input format and never a section in the host package.
bool is_ee_program(std::span<const std::byte>) noexcept;
Result<std::vector<std::byte>, ir::IrError>
serialize_ee_program(const EeProgram &);
Result<EeProgram, ir::IrError> parse_ee_program(std::span<const std::byte>);
Result<std::string, ir::IrError> format_ee_program(const EeProgram &,
                                                   bool data = true);
} // namespace reemotion::aot
