#include "reemotion/driver/disasm.hpp"
#include "reemotion/driver/logging.hpp"
#include <iostream>
#include <string_view>

int main(int argc, char **argv) {
  auto logging = reemotion::driver::parse_logging_arguments(argc, argv,
                                                            "reemotion-disasm");
  if (!logging) {
    std::cerr << logging.error().message
              << "\nUsage: reemotion-disasm ... [--log-level <level>] "
                 "[--log-dir <directory>]\n";
    return 2;
  }
  argc = static_cast<int>(logging->argv.size() - 1);
  argv = logging->argv.data();
  if (argc != 2) {
    std::cerr << "Usage: reemotion-disasm <PS2 ELF> [--log-level <level>] "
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
                          "Starting reemotion-disasm");
  const int status =
      reemotion::driver::disassemble(argv[1], std::cout, std::cerr);
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Finished; exit_code={}", status);
  return status;
}
