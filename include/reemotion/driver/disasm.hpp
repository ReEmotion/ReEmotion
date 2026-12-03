#pragma once

#include <filesystem>
#include <iosfwd>

namespace reemotion::driver {
// Structured tool workflow; argv parsing belongs to the executable.
int disassemble(const std::filesystem::path &input, std::ostream &output,
                std::ostream &diagnostics);
} // namespace reemotion::driver
