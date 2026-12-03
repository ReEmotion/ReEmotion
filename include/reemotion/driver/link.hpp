#pragma once

#include <filesystem>
#include <iosfwd>

namespace reemotion::driver {
// Structured tool workflow; argv parsing belongs to the executable.
int link_object(const std::filesystem::path &input,
                const std::filesystem::path &output, std::ostream &diagnostics);
} // namespace reemotion::driver
