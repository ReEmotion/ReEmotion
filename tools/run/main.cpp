#include "reemotion/driver/logging.hpp"
#include "reemotion/driver/run.hpp"
#include "reemotion/runtime/ee_arguments.hpp"
#include <iostream>
#include <string_view>

int main(int argc, char **argv) {
  auto logging =
      reemotion::driver::parse_logging_arguments(argc, argv, "reemotion-run");
  if (!logging) {
    std::cerr << logging.error().message
              << "\nUsage: reemotion-run ... [--log-level <level>] [--log-dir "
                 "<directory>]\n";
    return 2;
  }
  argc = static_cast<int>(logging->argv.size() - 1);
  argv = logging->argv.data();
  auto usage = [] {
    std::cerr
        << "Usage: reemotion-run [package.host.elf] [--window] [--no-audio] "
           "[--engine "
           "auto|interpreter] "
           "[--cop1 enabled|disabled] [--cop2 enabled|disabled] "
           "[--iop enabled|disabled] "
           "[--data-dir <directory>] "
           "[--iso <disc.iso>] [--profiling-output <file.reprof>] "
           "[--log-level "
           "<level>] [--log-dir <directory>] [-- <guest arguments...>]\n"
           "Without a package, --window opens the SDL window/input shell.\n";
    return 2;
  };
  if (argc < 2)
    return usage();
  reemotion::runtime::SerialOptions options;
  reemotion::host::WindowOptions window;
  std::filesystem::path package;
  options.iop_services = true;
  std::filesystem::path data_directory = "data";
  bool engine_seen = false, cop1_seen = false, cop2_seen = false,
       data_seen = false, iop_seen = false, iso_seen = false,
       profiling_seen = false;
  for (int i = 1; i < argc;) {
    const std::string_view argument(argv[i]);
    if (argument == "--no-audio") {
      window.audio = false;
      ++i;
      continue;
    }
    if (argument == "--window") {
      if (window.enabled)
        return usage();
      window.enabled = true;
      ++i;
      continue;
    }
    if (!argument.starts_with("--")) {
      if (!package.empty() || argument.empty())
        return usage();
      package = argv[i++];
      continue;
    }
    if (std::string_view(argv[i]) == "--") {
      for (++i; i < argc; ++i)
        options.arguments.emplace_back(argv[i]);
      break;
    }
    if (i + 1 == argc)
      return usage();
    const std::string_view key(argv[i]), value(argv[i + 1]);
    if (key == "--engine" && !engine_seen) {
      engine_seen = true;
      if (value == "interpreter")
        options.engine = reemotion::runtime::SerialEngine::interpreter;
      else if (value != "auto")
        return usage();
    } else if (key == "--cop1" && !cop1_seen) {
      cop1_seen = true;
      if (value == "enabled")
        options.cop1 = reemotion::interpreter::Cop1Access::enabled;
      else if (value == "disabled")
        options.cop1 = reemotion::interpreter::Cop1Access::disabled;
      else
        return usage();
    } else if (key == "--cop2" && !cop2_seen) {
      cop2_seen = true;
      if (value == "enabled")
        options.cop2 = reemotion::interpreter::Cop2Access::enabled;
      else if (value == "disabled")
        options.cop2 = reemotion::interpreter::Cop2Access::disabled;
      else
        return usage();
    } else if (key == "--iop" && !iop_seen) {
      iop_seen = true;
      if (value == "enabled")
        options.iop_services = true;
      else if (value == "disabled")
        options.iop_services = false;
      else
        return usage();
    } else if (key == "--data-dir" && !data_seen && !value.empty()) {
      data_seen = true;
      data_directory = value;
    } else if (key == "--profiling-output" && !profiling_seen &&
               !value.empty()) {
      profiling_seen = true;
      options.profiling_output.path = value;
    } else if (key == "--iso" && !iso_seen && !value.empty()) {
      iso_seen = true;
      options.iso_path = value;
    } else
      return usage();
    i += 2;
  }
  if (package.empty() && !window.enabled)
    return usage();
  auto arguments =
      reemotion::runtime::EeLaunchArguments::create(options.arguments);
  if (!arguments) {
    std::cerr << arguments.error().message << '\n';
    return usage();
  }
  auto config = reemotion::runtime::LaunchConfig::create(
      std::move(package), std::move(options), std::move(data_directory),
      std::move(window));
  if (!config) {
    std::cerr << "startup: " << config.error().message << ": "
              << config.error().code.message() << '\n';
    return 1;
  }
  auto logger = reemotion::support::LoggerManager::create(logging->options);
  if (!logger) {
    std::cerr << "logging: " << logger.error().message << ": "
              << logger.error().code.message() << '\n';
    return 1;
  }
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Starting reemotion-run");
  const int status =
      reemotion::driver::run_package(*config, std::cout, std::cerr);
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Finished; exit_code={}", status);
  return status;
}
