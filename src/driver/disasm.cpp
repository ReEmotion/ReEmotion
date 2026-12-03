#include "reemotion/driver/disasm.hpp"
#include "reemotion/aot/ps2_elf.hpp"
#include "reemotion/ps2/ee_decode.hpp"
#include "reemotion/support/logger.hpp"

#include <iomanip>
#include <iostream>

namespace {
void address(std::ostream &stream, std::uint32_t value) {
  stream << std::hex << std::setfill('0') << std::setw(8) << value << std::dec;
}
} // namespace

namespace reemotion::driver {
int disassemble(const std::filesystem::path &input, std::ostream &output,
                std::ostream &diagnostics) {
  support::log(support::LogLevel::info, "decode", "Disassembling {}",
               input.string());
  const auto image = reemotion::aot::read_ps2_elf(input);
  if (!image) {
    const auto &error = image.error();
    diagnostics << reemotion::aot::elf_error_name(error.kind)
                << " at file offset " << error.offset << ": " << error.message
                << '\n';
    return 1;
  }
  if (image->code_candidates().empty()) {
    diagnostics << "No executable-section code candidates are available\n";
    return 1;
  }
  bool failed = false;
  for (const auto &candidate : image->code_candidates()) {
    const auto bytes =
        image->file_bytes().subspan(candidate.offset, candidate.size);
    output << "# Code candidate, section " << candidate.section_index << '\n';
    for (std::size_t offset = 0; offset < bytes.size(); offset += 4) {
      const auto pc =
          candidate.guest_address + static_cast<std::uint32_t>(offset);
      const auto remaining = bytes.subspan(offset);
      const auto decoded = reemotion::ps2::decode_ee_bytes(remaining, pc);
      address(output, pc);
      output << "  ";
      if (decoded) {
        address(output, decoded->word);
        output << "  " << reemotion::ps2::format_ee_instruction(*decoded)
               << '\n';
        continue;
      }
      const auto &error = decoded.error();
      failed = true;
      if (remaining.size() < 4) {
        output << "          .byte ";
        for (std::size_t i = 0; i < remaining.size(); ++i) {
          if (i != 0)
            output << ", ";
          output << "0x" << std::hex << std::setw(2)
                 << std::to_integer<unsigned>(remaining[i]) << std::dec;
        }
        output << '\n';
      } else {
        address(output, error.word);
        output << "  .word 0x";
        address(output, error.word);
        output << '\n';
      }
      diagnostics << reemotion::ps2::decode_error_name(error.kind)
                  << " at guest PC 0x";
      address(diagnostics, pc);
      diagnostics << ": " << error.message << '\n';
    }
  }
  support::log(support::LogLevel::info, "decode",
               "Disassembly complete; code_candidates={} diagnostics={}",
               image->code_candidates().size(), failed);
  return failed ? 1 : 0;
}

} // namespace reemotion::driver
