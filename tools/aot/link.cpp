#include "reemotion/driver/link.hpp"
#include "commands.hpp"
#include "reemotion/driver/logging.hpp"
#include <iostream>
#include <string_view>

int reemotion::cli::link_main(int argc, char **argv) {
  auto logging =
      reemotion::driver::parse_logging_arguments(argc, argv, "reemotion-link");
  if (!logging) {
    std::cerr << logging.error().message
              << "\nUsage: reemotion-link ... [--log-level <level>] [--log-dir "
                 "<directory>]\n";
    return 2;
  }
  argc = static_cast<int>(logging->argv.size() - 1);
  argv = logging->argv.data();
  if (argc != 4 || std::string_view(argv[1]).empty() ||
      std::string_view(argv[1]).starts_with("--") ||
      std::string_view(argv[2]) != "--output" ||
      std::string_view(argv[3]).empty()) {
    std::cerr
        << "Usage: reemotion-link <input.o|objects-dir> --output <output.elf> "
           "[--log-level <level>] [--log-dir <directory>]\n";
    return 2;
  }
  auto logger = reemotion::support::LoggerManager::create(logging->options);
  if (!logger) {
    std::cerr << "logging: " << logger.error().message << ": "
              << logger.error().code.message() << '\n';
    return 1;
  }
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Starting reemotion-link");
  const int status =
      reemotion::driver::link_object(argv[1], argv[3], std::cerr);
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Finished; exit_code={}", status);
  return status;
}
