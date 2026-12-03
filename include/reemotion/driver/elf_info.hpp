#pragma once

#include <filesystem>
#include <iosfwd>

namespace reemotion::driver {
// Structured tool workflow; argv parsing belongs to the executable.
int inspect_elf(const std::filesystem::path &input, std::ostream &output,
                std::ostream &diagnostics);
} // namespace reemotion::driver
