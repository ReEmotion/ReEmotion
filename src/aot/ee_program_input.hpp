#pragma once
#include "reemotion/aot/ee_program.hpp"
namespace reemotion::aot::detail {
struct EeInputFile {
  std::string name;
  std::vector<std::byte> bytes;
  std::optional<std::uint32_t> base;
  std::vector<std::uint32_t> entries;
};
Result<std::vector<EeInputFile>, ir::IrError>
read_iso_ee_files(const std::filesystem::path &);
} // namespace reemotion::aot::detail
