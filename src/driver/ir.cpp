#include "reemotion/driver/ir.hpp"
#include "reemotion/aot/vu_discovery.hpp"
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/logger.hpp"
#include <fstream>
#include <locale>
#include <ostream>
#include <sstream>
#include <string_view>

namespace {
void print_json(std::ostream &out, const reemotion::ir::Module &module) {
  out << "{\"wire_major\":3,\"wire_minor\":"
      << reemotion::ir::module_wire_minor(module.image)
      << ",\"module_id\":" << module.id
      << ",\"unit\":1,\"entry_pc\":" << module.entry_pc
      << ",\"semantic_profile_id\":" << module.semantic_profile_id
      << ",\"timing_profile_id\":" << module.timing_profile_id
      << ",\"required_features\":" << module.required_features
      << ",\"source_image_id\":" << module.image.id
      << ",\"source_image_bytes\":" << module.image.bytes.size()
      << ",\"blocks\":[";
  bool comma = false;
  for (const auto &block : module.blocks) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"id\":" << block.id
        << ",\"first_instruction\":" << block.first_instruction
        << ",\"instruction_count\":" << block.instruction_count
        << ",\"first_guest_pc\":" << block.first_guest_pc
        << ",\"first_source_span\":" << block.first_source_span
        << ",\"source_span_count\":" << block.source_span_count << '}';
  }
  out << "],\"instructions\":[";
  comma = false;
  for (const auto &instruction : module.instructions) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"opcode_id\":" << static_cast<std::uint32_t>(instruction.opcode)
        << ",\"mnemonic\":\"" << reemotion::ps2::ee_mnemonic(instruction.opcode)
        << "\",\"guest_pc\":" << instruction.guest_pc
        << ",\"source_encoding\":" << instruction.source_encoding
        << ",\"cost_key\":" << instruction.cost_key << ",\"operands\":[";
    for (std::size_t i = 0; i < instruction.operand_count; ++i) {
      if (i)
        out << ',';
      const auto &operand = instruction.operands[i];
      out << "{\"kind\":" << static_cast<unsigned>(operand.kind)
          << ",\"bank\":" << static_cast<unsigned>(operand.bank)
          << ",\"index\":" << operand.index << ",\"width\":" << operand.width
          << ",\"lane_mask\":" << unsigned(operand.lane_mask)
          << ",\"value\":" << operand.value << '}';
    }
    out << "]}";
  }
  out << "],\"image_regions\":[";
  comma = false;
  for (const auto &region : module.image.regions) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"guest_start\":" << region.guest_start
        << ",\"byte_count\":" << region.byte_count
        << ",\"memory_size\":" << region.memory_size
        << ",\"image_offset\":" << region.image_offset
        << ",\"flags\":" << region.flags
        << ",\"alignment\":" << region.alignment
        << ",\"physical_address\":" << region.physical_address;
    if (region.installation == reemotion::ir::SourceInstallation::guest_copy)
      out << ",\"installation\":\"guest_copy\",\"copy_source\":"
          << region.copy_source;
    out << '}';
  }
  out << "],\"image_data_hex\":\"";
  constexpr char data_hex[] = "0123456789abcdef";
  for (const auto byte : module.image.bytes) {
    const auto value = std::to_integer<unsigned>(byte);
    out << data_hex[value >> 4] << data_hex[value & 15];
  }
  out << "\",\"source_spans\":[";

  comma = false;
  for (const auto &span : module.source_spans) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"guest_start\":" << span.guest_start
        << ",\"byte_count\":" << span.byte_count
        << ",\"image_offset\":" << span.image_offset
        << ",\"crc32c\":" << span.digest << '}';
  }
  out << "]}\n";
}
void json_string(std::ostream &out, std::string_view text) {
  constexpr char hex[] = "0123456789abcdef";
  out << '"';
  for (unsigned char c : text)
    if (c == '"' || c == '\\')
      out << '\\' << c;
    else if (c < 32)
      out << "\\u00" << hex[c >> 4] << hex[c & 15];
    else
      out << c;
  out << '"';
}
int process_program(const reemotion::driver::IrOptions &options,
                    reemotion::aot::EeProgram program, std::ostream &output,
                    std::ostream &diagnostics) {
  using namespace reemotion;
  std::vector<std::filesystem::path> inputs{
      options.load_ir.empty() ? options.input : options.load_ir};
  for (const auto &input : options.program.overlays)
    inputs.push_back(input.path);
  for (const auto &input : options.program.code_captures)
    inputs.push_back(input);
  for (const auto &input : inputs)
    for (const auto &out : {options.output, options.binary})
      if (!out.empty() && support::file_io::aliases(input, out)) {
        diagnostics << "Output must not replace an EE program input\n";
        return 1;
      }
  if (!options.output.empty() && !options.binary.empty() &&
      support::file_io::aliases(options.output, options.binary)) {
    diagnostics << "Inspection and binary outputs must use distinct paths\n";
    return 1;
  }
  auto bytes = aot::serialize_ee_program(program);
  if (!bytes) {
    diagnostics << bytes.error().message << '\n';
    return 1;
  }
  std::string inspection;
  if (options.format == "text") {
    auto text = aot::format_ee_program(program, !options.no_data);
    if (!text) {
      diagnostics << text.error().message << '\n';
      return 1;
    }
    inspection = std::move(*text);
    if (options.discover_vu)
      for (const auto &image : program.images) {
        if (!image.module.has_entry)
          continue;
        auto report = aot::discover_vu0_programs(image.module);
        if (!report) {
          diagnostics << report.error().message << '\n';
          return 1;
        }
        inspection += aot::format_vu_discovery(*report);
      }
  } else {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "{\"ee_program\":1,\"images\":[";
    bool comma = false;
    for (const auto &image : program.images) {
      if (comma)
        out << ',';
      out << "{\"name\":";
      json_string(out, image.name);
      out << ",\"role\":\"" << (comma ? "overlay" : "startup")
          << "\",\"module\":";
      print_json(out, image.module);
      out << '}';
      comma = true;
    }
    out << "],\"boundaries\":[";
    comma = false;
    for (const auto &b : program.boundaries) {
      if (comma)
        out << ',';
      out << "{\"image\":" << b.image << ",\"pc\":" << b.pc << ",\"reason\":";
      json_string(out, b.message);
      out << '}';
      comma = true;
    }
    out << "]}\n";
    inspection = out.str();
  }
  if (!options.binary.empty()) {
    auto result = support::file_io::publish(options.binary, *bytes);
    if (!result) {
      diagnostics << result.error().message << '\n';
      return 1;
    }
  }
  if (!options.output.empty()) {
    auto result = support::file_io::publish(
        options.output, {reinterpret_cast<const std::byte *>(inspection.data()),
                         inspection.size()});
    if (!result) {
      diagnostics << result.error().message << '\n';
      return 1;
    }
  } else {
    output << inspection;
    output.flush();
    if (!output) {
      diagnostics << "Cannot write EE program inspection\n";
      return 1;
    }
  }
  support::log(support::LogLevel::info, "ir",
               "EE program ready; images={} boundaries={}",
               program.images.size(), program.boundaries.size());
  return 0;
}
} // namespace
namespace reemotion::driver {
int process_ir(const IrOptions &options, std::ostream &output,
               std::ostream &diagnostics) {
  const bool load_ir = !options.load_ir.empty();
  const auto &input_path = load_ir ? options.load_ir : options.input;
  support::log(support::LogLevel::info, "ir", "{} {}",
               load_ir ? "Reading PS2 IR" : "Lifting ELF", input_path);
  const std::string_view format = options.format, output_path = options.output,
                         binary_path = options.binary;
  std::optional<std::vector<std::byte>> standalone;
  if (load_ir) {
    auto bytes = support::file_io::read(input_path);
    if (!bytes) {
      diagnostics << bytes.error().message << '\n';
      return 1;
    }
    if (aot::is_ee_program(*bytes)) {
      auto program = aot::parse_ee_program(*bytes);
      if (!program) {
        diagnostics << program.error().message << '\n';
        return 1;
      }
      return process_program(options, std::move(*program), output, diagnostics);
    }
    standalone = std::move(*bytes);
  } else if (options.program.iso || options.discover_code ||
             !options.program.overlays.empty() ||
             !options.program.code_captures.empty()) {
    auto program = aot::read_ee_program(input_path, options.program);
    if (!program) {
      diagnostics << ir::ir_error_name(program.error().kind) << " at offset "
                  << program.error().offset << ": " << program.error().message
                  << '\n';
      return 1;
    }
    return process_program(options, std::move(*program), output, diagnostics);
  }
  auto load = [&]()
      -> reemotion::Result<reemotion::ir::Module, reemotion::ir::IrError> {
    if (load_ir) {
      ir::ProfileBindings bindings;
      if (standalone->size() >= ir::wire_header_bytes) {
        auto get = [&](std::size_t p, unsigned n) {
          std::uint64_t v = 0;
          for (unsigned i = 0; i < n; ++i)
            v |= std::to_integer<std::uint64_t>((*standalone)[p + i])
                 << (8 * i);
          return v;
        };
        bindings = {static_cast<std::uint32_t>(get(24, 4)),
                    static_cast<std::uint32_t>(get(32, 4)),
                    static_cast<std::uint32_t>(get(36, 4)), get(88, 8)};
      }
      return ir::parse_module(*standalone, bindings);
    }
    const auto elf = reemotion::aot::read_ps2_elf(input_path);
    if (!elf)
      return reemotion::failure(reemotion::ir::IrError{
          reemotion::ir::IrErrorKind::io, elf.error().offset,
          std::string(reemotion::aot::elf_error_name(elf.error().kind)) + ": " +
              elf.error().message});
    return reemotion::ir::lift_elf(*elf, {});
  };
  const auto loaded = load();
  if (!loaded) {
    diagnostics << reemotion::ir::ir_error_name(loaded.error().kind)
                << " at offset " << loaded.error().offset << ": "
                << loaded.error().message << '\n';
    return 1;
  }
  const ir::ProfileBindings bindings{loaded->id, loaded->semantic_profile_id,
                                     loaded->timing_profile_id,
                                     loaded->image.id};
  const auto bytes = reemotion::ir::serialize_module(*loaded, bindings);
  if (!bytes) {
    diagnostics << bytes.error().message << '\n';
    return 1;
  }
  auto aliases = [](const std::filesystem::path &a,
                    const std::filesystem::path &b) {
    std::error_code error;
    if (std::filesystem::equivalent(a, b, error) && !error)
      return true;
    error.clear();
    const auto left = std::filesystem::absolute(a, error);
    if (error)
      return false;
    const auto right = std::filesystem::absolute(b, error);
    return !error && left.lexically_normal() == right.lexically_normal();
  };
  for (auto path : {output_path, binary_path}) {
    if (!path.empty() && aliases(input_path, path)) {
      diagnostics << "Output must not replace the input file\n";
      return 1;
    }
  }
  if (!output_path.empty() && !binary_path.empty() &&
      aliases(output_path, binary_path)) {
    diagnostics << "Text/JSON and binary outputs must use distinct files\n";
    return 1;
  }
  std::string inspection;
  if (format == "text") {
    const auto text = reemotion::ir::format_module(
        *loaded, bindings, {.include_data = !options.no_data});
    if (!text) {
      diagnostics << text.error().message << '\n';
      return 1;
    }
    inspection = *text;
    if (options.discover_vu) {
      const auto discovery = aot::discover_vu0_programs(*loaded, {});
      if (!discovery) {
        diagnostics << discovery.error().message << '\n';
        return 1;
      }
      inspection += aot::format_vu_discovery(*discovery);
      support::log(support::LogLevel::debug, "ir",
                   "VU discovery report generated");
    }
  } else {
    std::ostringstream json;
    json.imbue(std::locale::classic());
    print_json(json, *loaded);
    inspection = json.str();
  }
  auto write = [](std::string_view path, const char *data, std::size_t size) {
    std::ofstream output(std::filesystem::path(path),
                         std::ios::binary | std::ios::trunc);
    output.write(data, static_cast<std::streamsize>(size));
    output.close();
    return static_cast<bool>(output);
  };
  if (!binary_path.empty() &&
      !write(binary_path, reinterpret_cast<const char *>(bytes->data()),
             bytes->size())) {
    diagnostics << "Failed to write PS2 IR binary output\n";
    return 1;
  }
  if (!output_path.empty()) {
    if (!write(output_path, inspection.data(), inspection.size())) {
      diagnostics << "Failed to write PS2 IR inspection output\n";
      return 1;
    }
  } else
    output << inspection;
  support::log(support::LogLevel::info, "ir",
               "Module {} ready; blocks={} wire_bytes={}", loaded->id,
               loaded->blocks.size(), bytes->size());
  return 0;
}

} // namespace reemotion::driver
