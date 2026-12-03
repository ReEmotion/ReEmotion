#include "reemotion/driver/elf_info.hpp"
#include "reemotion/driver/logging.hpp"
#include <iostream>
#include <string_view>

int main(int argc, char **argv) {
  auto logging = reemotion::driver::parse_logging_arguments(
      argc, argv, "reemotion-elf-info");
  if (!logging) {
    std::cerr << logging.error().message
              << "\nUsage: reemotion-elf-info ... [--log-level <level>] "
                 "[--log-dir <directory>]\n";
    return 2;
  }
  argc = static_cast<int>(logging->argv.size() - 1);
  argv = logging->argv.data();
  if (argc != 2) {
    std::cerr << "Usage: reemotion-elf-info <file> [--log-level <level>] "
                 "[--log-dir <directory>]\n";
    return 2;
  }
  auto logger = reemotion::support::LoggerManager::create(logging->options);
  if (!logger) {
    std::cerr << "logging: " << logger.error().message << ": "
              << logger.error().code.message() << '\n';
    return 1;
  }
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Starting reemotion-elf-info");
  const int status =
      reemotion::driver::inspect_elf(argv[1], std::cout, std::cerr);
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Finished; exit_code={}", status);
  return status;
}
