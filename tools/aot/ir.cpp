#include "reemotion/driver/ir.hpp"
#include "commands.hpp"
#include "reemotion/driver/logging.hpp"
#include <iostream>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/raw_ostream.h>
#include <string_view>

namespace {
bool parse_options(int argc, char **argv, reemotion::driver::IrOptions &out) {
  namespace cl = llvm::cl;
  cl::OptionCategory category("ReEmotion PS2 IR options");
  cl::opt<std::string> input(cl::Positional, cl::desc("<PS2 ELF>"),
                             cl::Optional, cl::cat(category));
  cl::opt<std::string> load("load-ir",
                            cl::desc("Read a standalone PS2 IR module"),
                            cl::cat(category));
  cl::opt<std::string> format("format",
                              cl::desc("Inspection format: text or json"),
                              cl::init("text"), cl::cat(category));
  cl::opt<std::string> output("output", cl::desc("Inspection output file"),
                              cl::cat(category));
  cl::opt<std::string> binary("emit-binary",
                              cl::desc("Standalone binary PS2 IR output"),
                              cl::cat(category));
  cl::opt<bool> no_data(
      "no-data", cl::desc("Omit initialized data bytes from text inspection"),
      cl::ValueDisallowed, cl::cat(category));
  cl::opt<bool> discover_vu(
      "discover-vu", cl::desc("Append bounded VU0 upload analysis (text only)"),
      cl::ValueDisallowed, cl::cat(category));
  cl::opt<bool> iso(
      "iso", cl::desc("Read BOOT2 and recognized overlay inputs from ISO9660"),
      cl::ValueDisallowed, cl::cat(category));
  cl::opt<bool> discover_code(
      "discover-code",
      cl::desc("Discover EE code from entry and symbol evidence"),
      cl::ValueDisallowed, cl::cat(category));
  cl::list<std::string> overlays(
      "overlay", cl::desc("Additional ELF, MWo3 or raw EE image"),
      cl::cat(category));
  cl::list<std::string> bases(
      "overlay-base", cl::desc("Load address for the preceding raw --overlay"),
      cl::cat(category));
  cl::list<std::string> entries(
      "overlay-entry", cl::desc("Executable root for the preceding --overlay"),
      cl::cat(category));
  cl::list<std::string> captures("code-capture",
                                 cl::desc("Import an EE runtime code capture"),
                                 cl::cat(category));
  cl::HideUnrelatedOptions(category);
  if (!cl::ParseCommandLineOptions(argc, argv, "ReEmotion PS2 IR frontend\n",
                                   &llvm::errs(), nullptr, true))
    return false;
  const cl::Option *unique_options[]{&input,       &load,   &format,
                                     &output,      &binary, &no_data,
                                     &discover_vu, &iso,    &discover_code};
  for (const auto *option : unique_options)
    if (option->getNumOccurrences() > 1)
      return false;
  if ((input.getNumOccurrences() && input.empty()) ||
      (load.getNumOccurrences() && load.empty()) ||
      (output.getNumOccurrences() && output.empty()) ||
      (binary.getNumOccurrences() && binary.empty()))
    return false;
  out = {input, load, format, output, binary, no_data, discover_vu};
  out.discover_code = discover_code;
  out.program.iso = iso;
  if (overlays.size() >= reemotion::aot::ee_program_max_images ||
      captures.size() > 4096 ||
      (!load.empty() &&
       (iso || discover_code || !overlays.empty() || !captures.empty())))
    return false;
  for (const auto &path : overlays) {
    if (path.empty())
      return false;
    out.program.overlays.push_back({path, {}, {}});
  }
  for (const auto &path : captures) {
    if (path.empty())
      return false;
    out.program.code_captures.emplace_back(path);
  }
  auto preceding = [&](unsigned position) -> std::optional<std::size_t> {
    std::optional<std::size_t> result;
    for (std::size_t i = 0; i < overlays.size(); ++i)
      if (overlays.getPosition(i) < position)
        result = i;
    return result;
  };
  for (std::size_t i = 0; i < bases.size(); ++i) {
    auto index = preceding(bases.getPosition(i));
    std::uint32_t value{};
    if (!index || out.program.overlays[*index].load_address ||
        llvm::StringRef(bases[i]).getAsInteger(0, value))
      return false;
    out.program.overlays[*index].load_address = value;
  }
  for (std::size_t i = 0; i < entries.size(); ++i) {
    auto index = preceding(entries.getPosition(i));
    std::uint32_t value{};
    if (!index || llvm::StringRef(entries[i]).getAsInteger(0, value) ||
        out.program.overlays[*index].entries.size() >= 65536)
      return false;
    out.program.overlays[*index].entries.push_back(value);
  }
  return (!out.input.empty() + !out.load_ir.empty()) == 1 &&
         (out.format == "text" || out.format == "json") &&
         ((!out.no_data && !out.discover_vu) || out.format == "text");
}
} // namespace
int reemotion::cli::ir_main(int argc, char **argv) {
  auto logging =
      reemotion::driver::parse_logging_arguments(argc, argv, "reemotion-ir");
  if (!logging) {
    std::cerr << logging.error().message
              << "\nUsage: reemotion-ir ... [--log-level <level>] [--log-dir "
                 "<directory>]\n";
    return 2;
  }
  argc = static_cast<int>(logging->argv.size() - 1);
  argv = logging->argv.data();
  reemotion::driver::IrOptions options;
  if (!parse_options(argc, argv, options)) {
    std::cerr
        << "Usage: reemotion-ir <PS2 ELF> [--iso] [--discover-code] "
           "[--overlay <image> [--overlay-base <address>] [--overlay-entry "
           "<PC>]...] "
           "[--code-capture <file>] "
           "| --load-ir <module.ps2ir|program.ps2ir> "
           "[--format text|json] [--no-data (text only)] "
           "[--discover-vu (text only)] [--output <file>] [--emit-binary "
           "<module.ps2ir>] [--log-level <level>] [--log-dir <directory>]\n";
    return 2;
  }
  auto logger = reemotion::support::LoggerManager::create(logging->options);
  if (!logger) {
    std::cerr << "logging: " << logger.error().message << ": "
              << logger.error().code.message() << '\n';
    return 1;
  }
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Starting reemotion-ir");
  const int status =
      reemotion::driver::process_ir(options, std::cout, std::cerr);
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Finished; exit_code={}", status);
  return status;
}
