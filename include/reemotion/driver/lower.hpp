#pragma once

#include "reemotion/aot/llvm_lowering.hpp"
#include <filesystem>
#include <iosfwd>

namespace reemotion::driver {
// Structured tool workflow; argv parsing belongs to the executable.
struct LowerOptions {
  std::filesystem::path input, output;
  std::vector<std::filesystem::path> iop_irx;
  aot::LoweringOptions lowering;
  bool object = false;
  bool objects = false;
  bool thinlto_llvm = false;
  bool vu_only = false;
  bool include_vu = false;
};
int lower(const LowerOptions &options, std::ostream &output,
          std::ostream &diagnostics);
} // namespace reemotion::driver
