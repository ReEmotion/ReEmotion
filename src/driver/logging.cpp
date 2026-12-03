#include "reemotion/driver/logging.hpp"

namespace reemotion::driver {
Result<LoggingArguments> parse_logging_arguments(int argc, char **argv,
                                                 std::string_view tool) {
  LoggingArguments result;
  result.options.tool_name = tool;
  bool level_seen = false, directory_seen = false, positional = false;
  for (int i = 0; i < argc; ++i) {
    const std::string_view argument(argv[i]);
    if (argument == "--")
      positional = true;
    if (i && !positional &&
        (argument == "--log-level" || argument == "--log-dir")) {
      const bool level = argument == "--log-level";
      bool &seen = level ? level_seen : directory_seen;
      if (seen || i + 1 == argc || std::string_view(argv[i + 1]).empty() ||
          std::string_view(argv[i + 1]).starts_with("--"))
        return failure(Error{{},
                             "Invalid or duplicate logging option: " +
                                 std::string(argument)});
      seen = true;
      const std::string_view value(argv[++i]);
      if (level) {
        auto parsed = support::parse_log_level(value);
        if (!parsed)
          return failure(std::move(parsed).take_error());
        result.options.level = *parsed;
      } else
        result.options.directory = value;
    } else
      result.argv.push_back(argv[i]);
  }
  // LLVM's argv consumers expect a null sentinel after argc.
  result.argv.push_back(nullptr);
  return result;
}
} // namespace reemotion::driver
