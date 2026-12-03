#pragma once
#include "reemotion/aot/ee_program.hpp"

#include <filesystem>
#include <iosfwd>
#include <string>

namespace reemotion::driver {
// Structured tool workflow; argv parsing belongs to the executable.
struct IrOptions {
  std::string input, load_ir, format = "text", output, binary;
  bool no_data = false;
  bool discover_vu = false;
  bool discover_code = false;
  aot::EeProgramOptions program;
};
int process_ir(const IrOptions &options, std::ostream &output,
               std::ostream &diagnostics);
} // namespace reemotion::driver
