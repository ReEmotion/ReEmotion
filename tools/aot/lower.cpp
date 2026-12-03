#include "reemotion/driver/lower.hpp"
#include "commands.hpp"
#include "reemotion/driver/logging.hpp"
#include <algorithm>
#include <charconv>
#include <iostream>
#include <string_view>

int reemotion::cli::lower_main(int argc, char **argv) {
  auto logging =
      reemotion::driver::parse_logging_arguments(argc, argv, "reemotion-lower");
  if (!logging) {
    std::cerr << logging.error().message
              << "\nUsage: reemotion-lower ... [--log-level <level>] "
                 "[--log-dir <directory>]\n";
    return 2;
  }
  argc = static_cast<int>(logging->argv.size() - 1);
  argv = logging->argv.data();
  auto usage = [] {
    std::cerr
        << "Usage: reemotion-lower <module.ps2ir> [--vu-only | --include-vu] "
           "[--iop-irx <file> (object "
           "or thinlto-llvm only)] "
           "[--emit llvm|aot-llvm|stub-llvm|thinlto-llvm|obj|objects] [--opt "
           "none|ssa|O2|O3] [--target x86_64|aarch64] [--fp-profile "
           "compatible|fast|accurate] [--output "
           "<file|directory>] [--threads <N>] [--profiling] "
           "[--profiling-accesses|--profiling-helpers] "
           "[--profiling-point <hex-PC> ...] [--log-level "
           "<level>] [--log-dir "
           "<directory>]\n";
    return 2;
  };
  if (argc < 2 || std::string_view(argv[1]).empty() ||
      std::string_view(argv[1]).starts_with("--"))
    return usage();
  reemotion::driver::LowerOptions options;
  options.input = argv[1];
  bool optimization_seen = false;
  bool emit_seen = false;
  bool target_seen = false;
  bool threads_seen = false;
  for (int i = 2; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--vu-only") {
      if (options.vu_only)
        return usage();
      options.vu_only = true;
      continue;
    }
    if (std::string_view(argv[i]) == "--include-vu") {
      if (options.include_vu)
        return usage();
      options.include_vu = true;
      continue;
    }
    if (std::string_view(argv[i]) == "--profiling-accesses") {
      if (options.lowering.profiling_accesses)
        return usage();
      options.lowering.profiling_accesses = true;
      continue;
    }
    if (std::string_view(argv[i]) == "--profiling-helpers") {
      if (options.lowering.profiling_helpers)
        return usage();
      options.lowering.profiling_helpers = true;
      continue;
    }
    if (std::string_view(argv[i]) == "--profiling") {
      if (options.lowering.profiling)
        return usage();
      options.lowering.profiling = true;
      continue;
    }
    if (i + 1 >= argc)
      return usage();
    const std::string_view key(argv[i]), value(argv[++i]);
    if (value.empty())
      return usage();
    if (key == "--profiling-point") {
      auto digits = value;
      if (digits.starts_with("0x") || digits.starts_with("0X"))
        digits.remove_prefix(2);
      std::uint32_t pc{};
      const auto parsed =
          std::from_chars(digits.data(), digits.data() + digits.size(), pc, 16);
      if (digits.empty() || parsed.ec != std::errc{} ||
          parsed.ptr != digits.data() + digits.size() || (pc & 3) ||
          options.lowering.profiling_points.size() == 4096 ||
          std::find(options.lowering.profiling_points.begin(),
                    options.lowering.profiling_points.end(),
                    pc) != options.lowering.profiling_points.end())
        return usage();
      options.lowering.profiling_points.push_back(pc);
    } else if (key == "--threads" && !threads_seen) {
      threads_seen = true;
      auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                    options.lowering.threads);
      if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
        return usage();
    } else if (key == "--target" && !target_seen) {
      target_seen = true;
      if (value == "x86_64")
        options.lowering.target = reemotion::aot::HostTarget::x86_64;
      else if (value == "aarch64")
        options.lowering.target = reemotion::aot::HostTarget::aarch64;
      else
        return usage();
    } else if (key == "--opt" && !optimization_seen) {
      optimization_seen = true;
      if (value == "none")
        options.lowering.optimization = reemotion::aot::LlvmOptimization::none;
      else if (value == "ssa")
        options.lowering.optimization = reemotion::aot::LlvmOptimization::ssa;
      else if (value == "O2")
        options.lowering.optimization = reemotion::aot::LlvmOptimization::o2;
      else if (value == "O3")
        options.lowering.optimization = reemotion::aot::LlvmOptimization::o3;
      else
        return usage();
    } else if (key == "--fp-profile" && !options.lowering.fp_profile) {
      if (value == "compatible")
        options.lowering.fp_profile = reemotion::ps2::Cop1Precision::compatible;
      else if (value == "fast")
        options.lowering.fp_profile = reemotion::ps2::Cop1Precision::fast;
      else if (value == "accurate")
        options.lowering.fp_profile = reemotion::ps2::Cop1Precision::accurate;
      else
        return usage();
    } else if (key == "--emit" && !emit_seen) {
      emit_seen = true;
      if (value == "thinlto-llvm") {
        options.thinlto_llvm = true;
      } else if (value == "objects") {
        options.object = true;
        options.objects = true;
      } else if (value == "obj")
        options.object = true;
      else if (value == "aot-llvm")
        options.lowering.module_output = reemotion::aot::LlvmModuleOutput::aot;
      else if (value == "stub-llvm")
        options.lowering.module_output = reemotion::aot::LlvmModuleOutput::stub;
      else if (value != "llvm")
        return usage();
    } else if (key == "--iop-irx")
      options.iop_irx.emplace_back(value);
    else if (key == "--output" && options.output.empty())
      options.output = value;
    else
      return usage();
  }
  if (options.lowering.profiling_accesses && !options.lowering.profiling)
    return usage();
  if (options.lowering.profiling_helpers &&
      (!options.lowering.profiling || options.lowering.profiling_accesses ||
       !options.lowering.profiling_points.empty()))
    return usage();
  if (!options.lowering.profiling_points.empty() &&
      (!options.lowering.profiling || options.lowering.profiling_accesses))
    return usage();
  if (options.vu_only && options.lowering.profiling)
    return usage();
  if (options.vu_only && options.include_vu)
    return usage();
  if (threads_seen && (!options.object && !options.thinlto_llvm))
    return usage();
  if (threads_seen && options.vu_only)
    return usage();
  if ((options.objects || options.thinlto_llvm) && options.vu_only)
    return usage();
  if ((options.object || options.thinlto_llvm) && options.output.empty())
    return usage();
  if (!options.iop_irx.empty() &&
      ((!options.object && !options.thinlto_llvm) || options.vu_only))
    return usage();
  auto logger = reemotion::support::LoggerManager::create(logging->options);
  if (!logger) {
    std::cerr << "logging: " << logger.error().message << ": "
              << logger.error().code.message() << '\n';
    return 1;
  }
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Starting reemotion-lower");
  const int status = reemotion::driver::lower(options, std::cout, std::cerr);
  reemotion::support::log(reemotion::support::LogLevel::info, "tool",
                          "Finished; exit_code={}", status);
  return status;
}
