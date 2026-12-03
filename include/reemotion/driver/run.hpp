#pragma once

#include "reemotion/runtime/launch_config.hpp"
#include <iosfwd>

namespace reemotion::driver {
// Structured tool workflow; argv parsing belongs to the executable.
int run_package(const runtime::LaunchConfig &config, std::ostream &output,
                std::ostream &diagnostics);
} // namespace reemotion::driver
