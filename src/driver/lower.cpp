#include "reemotion/driver/lower.hpp"
#include "reemotion/aot/ee_program.hpp"
#include "reemotion/aot/vu_lowering.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/logger.hpp"
#include <algorithm>
#include <iterator>
#include <ostream>
#include <set>
#include <sstream>
#include <tuple>
#include <unistd.h>
namespace reemotion::driver {
int lower(const LowerOptions &options, std::ostream &output,
          std::ostream &diagnostics) {
  support::log(support::LogLevel::info, "aot", "Lowering {} to {}",
               options.input.string(), options.object ? "object" : "LLVM IR");
  if (!options.output.empty() &&
      support::file_io::aliases(options.input, options.output)) {
    diagnostics << "Output must not replace the input module\n";
    return 1;
  }
  std::vector<ir::Module> additional_ee;
  auto load = [&]() -> Result<ir::Module, ir::IrError> {
    auto bytes = support::file_io::read(options.input);
    if (!bytes)
      return failure(
          ir::IrError{ir::IrErrorKind::io, 0, bytes.error().message});
    if (aot::is_ee_program(*bytes)) {
      auto program = aot::parse_ee_program(*bytes);
      if (!program)
        return failure(program.error());
      additional_ee.reserve(program->images.size() - 1);
      for (std::size_t i = 1; i < program->images.size(); ++i)
        additional_ee.push_back(std::move(program->images[i].module));
      return std::move(program->images.front().module);
    }
    ir::ProfileBindings bindings;
    // Inspect only the bounded binding field; parse_module validates all
    // enclosing structure, versions and identity before using any records.
    if (bytes->size() >= ir::wire_header_bytes) {
      auto get = [&](std::size_t p, unsigned n) {
        std::uint64_t v = 0;
        for (unsigned i = 0; i < n; ++i)
          v |= std::to_integer<std::uint64_t>((*bytes)[p + i]) << (8 * i);
        return v;
      };
      bindings = {static_cast<std::uint32_t>(get(24, 4)),
                  static_cast<std::uint32_t>(get(32, 4)),
                  static_cast<std::uint32_t>(get(36, 4)), get(88, 8)};
    }
    return ir::parse_module(*bytes, bindings);
  };
  auto input = load();
  if (!input) {
    diagnostics << reemotion::ir::ir_error_name(input.error().kind)
                << " at offset " << input.error().offset << ": "
                << input.error().message << '\n';
    return 1;
  }
  if (options.vu_only && options.include_vu) {
    diagnostics << "--vu-only and --include-vu are mutually exclusive\n";
    return 2;
  }
  if (!options.vu_only && !options.output.empty() && input->image.elf_hash) {
    std::vector<std::filesystem::path> directories;
    if (options.objects || options.thinlto_llvm)
      directories.push_back(options.output);
    directories.push_back(options.output.parent_path().empty()
                              ? std::filesystem::path(".")
                              : options.output.parent_path());
    std::set<std::filesystem::path> capture_paths;
    for (const auto &directory : directories) {
      auto paths =
          aot::find_ee_code_captures(directory, *input->image.elf_hash);
      if (!paths) {
        diagnostics << paths.error().message << '\n';
        return 1;
      }
      capture_paths.insert(paths->begin(), paths->end());
    }
    if (!capture_paths.empty()) {
      aot::EeProgram program;
      program.images.push_back({"startup", std::move(*input)});
      for (auto &m : additional_ee)
        program.images.push_back({"overlay", std::move(m)});
      const std::vector paths(capture_paths.begin(), capture_paths.end());
      auto imported =
          aot::append_ee_code_captures(program, paths, 1048576, true);
      if (!imported) {
        diagnostics << imported.error().message << '\n';
        return 1;
      }
      diagnostics << "EE capture import: " << *imported
                  << " code versions from " << paths.size() << " files\n";
      for (const auto &boundary : program.boundaries)
        if (boundary.message.starts_with("EE capture"))
          diagnostics << boundary.message << " (guest PC " << boundary.pc
                      << ")\n";
      input = std::move(program.images[0].module);
      additional_ee.clear();
      for (std::size_t i = 1; i < program.images.size(); ++i)
        additional_ee.push_back(std::move(program.images[i].module));
    }
  }
  if (options.vu_only && !additional_ee.empty()) {
    diagnostics << "--vu-only requires one EE input image\n";
    return 2;
  }
  std::vector<ps2::VuBlock> blocks;
  if (options.include_vu) {
    auto collect = [&](const ir::Module &image) -> bool {
      if (!image.has_entry)
        return true;
      auto report = aot::discover_vu0_programs(image);
      if (!report) {
        diagnostics << report.error().message << '\n';
        return false;
      }
      auto found = aot::collect_vu0_blocks(*report);
      blocks.insert(blocks.end(), std::make_move_iterator(found.begin()),
                    std::make_move_iterator(found.end()));
      for (const auto &boundary : report->boundaries) {
        diagnostics << "VU analysis at guest PC " << boundary.guest_pc << ": "
                    << boundary.message << '\n';
        support::log(support::LogLevel::debug, "aot",
                     "VU analysis boundary; guest_pc={:#x}: {}",
                     boundary.guest_pc, boundary.message);
      }
      return true;
    };
    if (!collect(*input))
      return 1;
    for (const auto &image : additional_ee)
      if (!collect(image))
        return 1;
    auto key = [](const auto &b) {
      return std::tie(b.unit, b.micro_pc, b.bytes);
    };
    std::sort(blocks.begin(), blocks.end(),
              [&](const auto &a, const auto &b) { return key(a) < key(b); });
    blocks.erase(std::unique(blocks.begin(), blocks.end(),
                             [&](const auto &a, const auto &b) {
                               return key(a) == key(b);
                             }),
                 blocks.end());
    support::log(support::LogLevel::debug, "aot", "Discovered {} VU blocks",
                 blocks.size());
  }
  if (options.object || options.thinlto_llvm) {
    std::vector<iop::Module> iop_modules;
    for (const auto &path : options.iop_irx) {
      if (support::file_io::aliases(path, options.output)) {
        diagnostics << "Output must not replace the IOP input\n";
        return 1;
      }
      auto bytes = support::file_io::read(path);
      if (!bytes) {
        diagnostics << bytes.error().message << '\n';
        return 1;
      }
      auto module = iop::read_irx(*bytes);
      if (!module) {
        diagnostics << "IOP at offset " << module.error().offset << ": "
                    << module.error().message << '\n';
        return 1;
      }
      module->id = static_cast<unsigned>(iop_modules.size() + 1);
      iop_modules.push_back(std::move(*module));
    }
    ir::ProfileBindings bindings{input->id, input->semantic_profile_id,
                                 input->timing_profile_id, input->image.id};
    if (options.objects || options.thinlto_llvm) {
      const bool text = options.thinlto_llvm;
      const std::string manifest_name = text ? "modules.list" : "objects.list";
      const std::string manifest_header =
          text ? "REEMOTION-THINLTO-LLVM-1" : "REEMOTION-OBJECTS-1";
      const std::string extension = text ? ".ll" : ".o";
      auto compile = [&]()
          -> Result<std::vector<std::vector<std::byte>>, aot::CodegenError> {
        if (!text)
          return aot::compile_module_to_objects(*input, options.lowering,
                                                bindings, blocks, iop_modules,
                                                additional_ee);
        auto modules = aot::compile_module_to_thinlto_llvm(
            *input, options.lowering, bindings, blocks, iop_modules,
            additional_ee);
        if (!modules)
          return failure(modules.error());
        std::vector<std::vector<std::byte>> bytes;
        bytes.reserve(modules->size());
        for (const auto &module : *modules) {
          const auto *begin =
              reinterpret_cast<const std::byte *>(module.data());
          bytes.emplace_back(begin, begin + module.size());
        }
        return bytes;
      };
      auto result = compile();
      if (!result) {
        diagnostics << "codegen at guest PC " << result.error().guest_pc << ": "
                    << result.error().message << '\n';
        return 1;
      }
      std::error_code ec;
      auto staging = options.output;
      staging += ".pending-" + std::to_string(getpid());
      if (!std::filesystem::create_directory(staging, ec)) {
        diagnostics << "Cannot create output-set staging directory: "
                    << ec.message() << '\n';
        return 1;
      }
      struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
          std::error_code e;
          std::filesystem::remove_all(path, e);
        }
      } cleanup{staging};
      std::string list = manifest_header + "\n";
      for (unsigned n = 0; n < result->size(); ++n) {
        auto name = "unit-" + std::to_string(n) + extension;
        auto written = support::file_io::publish(staging / name, (*result)[n]);
        if (!written) {
          diagnostics << written.error().message << '\n';
          return 1;
        }
        list += name + "\n";
      }
      auto written = support::file_io::publish(
          staging / manifest_name,
          {reinterpret_cast<const std::byte *>(list.data()), list.size()});
      if (!written) {
        diagnostics << written.error().message << '\n';
        return 1;
      }
      // Publish the complete directory only after every unit and its ordered
      // manifest are ready. A failed replacement restores the previous set.
      auto backup = options.output;
      backup += ".previous-" + std::to_string(getpid());
      const bool existed = std::filesystem::exists(options.output, ec);
      if (ec) {
        diagnostics << ec.message() << '\n';
        return 1;
      }
      if (existed) {
        if (!std::filesystem::is_directory(options.output, ec) ||
            !std::filesystem::is_regular_file(options.output / manifest_name,
                                              ec) ||
            std::filesystem::exists(backup, ec)) {
          diagnostics << "Output must be an output-set directory\n";
          return 1;
        }
        auto old_manifest =
            support::file_io::read(options.output / manifest_name);
        if (!old_manifest) {
          diagnostics << old_manifest.error().message << '\n';
          return 1;
        }
        std::istringstream old_list(
            std::string(reinterpret_cast<const char *>(old_manifest->data()),
                        old_manifest->size()));
        std::string member;
        std::set<std::string> members{manifest_name};
        if (!std::getline(old_list, member) || member != manifest_header) {
          diagnostics << "Invalid existing output-set manifest\n";
          return 1;
        }
        while (std::getline(old_list, member)) {
          if (member.empty() ||
              member.find_first_of("/\\\r") != std::string::npos ||
              member.find('\0') != std::string::npos ||
              !member.ends_with(extension) || !members.insert(member).second ||
              members.size() > 65536) {
            diagnostics << "Invalid existing output-set member\n";
            return 1;
          }
        }
        for (std::filesystem::directory_iterator it(options.output, ec), end;
             !ec && it != end; it.increment(ec)) {
          const auto status = it->symlink_status(ec);
          if (ec || !std::filesystem::is_regular_file(status) ||
              !members.erase(it->path().filename().string())) {
            diagnostics << "Output-set output contains unrelated files\n";
            return 1;
          }
        }
        if (ec || !members.empty() ||
            std::filesystem::is_symlink(options.output, ec)) {
          diagnostics << "Invalid output-set output directory\n";
          return 1;
        }
        std::filesystem::rename(options.output, backup, ec);
        if (ec) {
          diagnostics << ec.message() << '\n';
          return 1;
        }
      }
      std::filesystem::rename(staging, options.output, ec);
      if (ec) {
        diagnostics << ec.message() << '\n';
        if (existed) {
          std::error_code rollback;
          std::filesystem::rename(backup, options.output, rollback);
        }
        return 1;
      }
      if (existed)
        std::filesystem::remove_all(backup, ec);
      support::log(support::LogLevel::info, "aot",
                   "Output set emitted; format={} units={}",
                   text ? "thinlto-llvm" : "objects", result->size());
      return 0;
    }
    const auto result =
        options.vu_only
            ? aot::compile_vu0_kernels_to_object(*input, options.lowering)
            : aot::compile_module_to_object(*input, options.lowering, bindings,
                                            blocks, iop_modules, additional_ee);
    if (!result) {
      diagnostics << "codegen at guest PC " << result.error().guest_pc << ": "
                  << result.error().message << '\n';
      return 1;
    }
    const auto written = support::file_io::publish(options.output, *result);
    if (!written) {
      diagnostics << written.error().message << '\n';
      return 1;
    }
    support::log(support::LogLevel::info, "aot", "Object emitted; bytes={}",
                 result->size());
    return 0;
  }
  ir::ProfileBindings bindings{input->id, input->semantic_profile_id,
                               input->timing_profile_id, input->image.id};
  const auto result =
      options.vu_only
          ? aot::lower_vu0_kernels_to_llvm(*input, options.lowering)
          : aot::lower_module_with_vu_to_llvm(*input, blocks, options.lowering,
                                              bindings, additional_ee);
  if (!result) {
    diagnostics << reemotion::aot::lowering_error_name(result.error().kind)
                << " at guest PC 0x" << std::hex << result.error().guest_pc
                << ": " << result.error().message << '\n';
    return 1;
  }
  if (options.output.empty()) {
    output << *result;
    output.flush();
    if (!output) {
      diagnostics << "Failed to write LLVM IR to stdout\n";
      return 1;
    }
    support::log(support::LogLevel::info, "aot", "LLVM IR emitted; bytes={}",
                 result->size());
    return 0;
  }
  const auto written = support::file_io::publish(
      options.output,
      {reinterpret_cast<const std::byte *>(result->data()), result->size()});
  if (!written) {
    diagnostics << written.error().message << '\n';
    return 1;
  }
  support::log(support::LogLevel::info, "aot", "LLVM IR emitted; bytes={}",
               result->size());
  return 0;
}

} // namespace reemotion::driver
