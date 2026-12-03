#pragma once
#include "reemotion/support/logger.hpp"
#include <vector>

namespace reemotion::driver {
struct LoggingArguments {
  support::LoggerOptions options;
  std::vector<char *> argv;
};
// Extract common logging flags before the tool's existing parser runs.
[[nodiscard]] Result<LoggingArguments>
parse_logging_arguments(int argc, char **argv, std::string_view tool);
} // namespace reemotion::driver
