#include "reemotion/driver/elf_info.hpp"
#include "reemotion/aot/ps2_elf.hpp"
#include "reemotion/support/logger.hpp"

#include <iostream>
#include <string_view>

namespace {
void json_string(std::ostream &output, std::string_view value) {
  constexpr char hex[] = "0123456789abcdef";
  output << '"';
  for (unsigned char c : value) {
    if (c == '"' || c == '\\')
      output << '\\' << static_cast<char>(c);
    else if (c < 0x20 || c >= 0x80) {
      // ELF names are byte strings, not guaranteed UTF-8.
      output << "\\u00" << hex[c >> 4] << hex[c & 15];
    } else
      output << static_cast<char>(c);
  }
  output << '"';
}
void print_image(std::ostream &output, const reemotion::aot::Ps2Elf &image) {
  const auto &h = image.header();
  output << "{\"header\":{\"class\":32,\"little_endian\":true,\"os_abi\":"
         << unsigned(h.os_abi) << ",\"abi_version\":" << unsigned(h.abi_version)
         << ",\"type\":" << h.type << ",\"machine\":" << h.machine
         << ",\"version\":" << h.version << ",\"entry\":" << h.entry
         << ",\"flags\":" << h.flags << ",\"header_size\":" << h.header_size
         << ",\"program_offset\":" << h.program_offset
         << ",\"program_entry_size\":" << h.program_entry_size
         << ",\"program_count\":" << h.program_count
         << ",\"section_offset\":" << h.section_offset
         << ",\"section_entry_size\":" << h.section_entry_size
         << ",\"section_count\":" << h.section_count
         << ",\"section_name_index\":" << h.section_name_index
         << "},\"program_headers\":[";
  bool comma = false;
  for (const auto &p : image.programs()) {
    if (comma)
      output << ',';
    comma = true;
    output << "{\"type\":" << p.type << ",\"offset\":" << p.offset
           << ",\"virtual_address\":" << p.virtual_address
           << ",\"physical_address\":" << p.physical_address
           << ",\"file_size\":" << p.file_size
           << ",\"memory_size\":" << p.memory_size << ",\"flags\":" << p.flags
           << ",\"alignment\":" << p.alignment
           << ",\"zero_fill_bytes\":" << p.zero_fill_bytes() << '}';
  }
  output << "],\"section_headers\":[";
  comma = false;
  for (const auto &s : image.sections()) {
    if (comma)
      output << ',';
    comma = true;
    output << "{\"name\":";
    json_string(output, s.name);
    output << ",\"name_offset\":" << s.name_offset << ",\"type\":" << s.type
           << ",\"flags\":" << s.flags << ",\"address\":" << s.address
           << ",\"offset\":" << s.offset << ",\"size\":" << s.size
           << ",\"link\":" << s.link << ",\"info\":" << s.info
           << ",\"alignment\":" << s.alignment
           << ",\"entry_size\":" << s.entry_size << '}';
  }
  output << "],\"code_classification_available\":"
         << (image.code_classification_available() ? "true" : "false")
         << ",\"code_candidates\":[";
  comma = false;
  for (const auto &c : image.code_candidates()) {
    if (comma)
      output << ',';
    comma = true;
    output << "{\"section_index\":" << c.section_index
           << ",\"program_index\":" << c.program_index
           << ",\"guest_address\":" << c.guest_address
           << ",\"offset\":" << c.offset << ",\"size\":" << c.size << '}';
  }
  output << "]}\n";
}
} // namespace

namespace reemotion::driver {
int inspect_elf(const std::filesystem::path &input, std::ostream &output,
                std::ostream &diagnostics) {
  support::log(support::LogLevel::info, "elf", "Inspecting {}", input.string());
  const auto result = reemotion::aot::read_ps2_elf(input);
  if (!result) {
    const auto &error = result.error();
    diagnostics << reemotion::aot::elf_error_name(error.kind)
                << " at file offset " << error.offset << ": " << error.message
                << '\n';
    return 1;
  }
  print_image(output, result.value());
  support::log(support::LogLevel::info, "elf",
               "Inspection complete; code_candidates={}",
               result->code_candidates().size());
  return 0;
}

} // namespace reemotion::driver
