#include "reemotion/ir/ps2_ir.hpp"

#include <algorithm>
#include <iomanip>
#include <locale>
#include <sstream>

namespace reemotion::ir {
namespace {
void hex32(std::ostream &out, std::uint32_t value) {
  out << "0x" << std::hex << std::setfill('0') << std::setw(8) << value
      << std::dec;
}
void operand_text(std::ostream &out, const Operand &operand) {
  using K = ps2::OperandKind;
  switch (operand.kind) {
  case K::reg:
    out << (operand.bank == ps2::RegisterBank::ee_cop0   ? "cop0.r"
            : operand.bank == ps2::RegisterBank::ee_fpr  ? "fpr.r"
            : operand.bank == ps2::RegisterBank::ee_fcr  ? "fcr.r"
            : operand.bank == ps2::RegisterBank::vu0_vf  ? "vu0.vf"
            : operand.bank == ps2::RegisterBank::vu0_vi  ? "vu0.vi"
            : operand.bank == ps2::RegisterBank::vu0_ccr ? "vu0.ccr"
                                                         : "gpr.r")
        << operand.index << ":i" << operand.width;
    if (operand.lane_mask)
      out << "[mask=" << unsigned(operand.lane_mask) << "]";
    break;
  case K::signed_immediate: {
    // Current EE signed operands carry sign-extended imm16 bits. Recover a
    // representable signed value without relying on unsigned-to-signed casts.
    const auto signed_value =
        static_cast<std::int32_t>((operand.value & 0xffffU) ^ 0x8000U) - 0x8000;
    out << "simm" << operand.width << '(' << signed_value << ')';
    break;
  }
  case K::unsigned_immediate:
    out << "uimm" << operand.width << '(' << operand.value << ')';
    break;
  case K::lane_mask:
    out << "mask4(" << operand.value << ")";
    break;
  case K::component:
    out << "component2(" << operand.value << ')';
    break;
  case K::guest_target:
    out << "target" << operand.width << '(';
    hex32(out, static_cast<std::uint32_t>(operand.value));
    out << ')';
    break;
  }
}
} // namespace

Result<std::string, IrError> format_module(const Module &module,
                                           const ProfileBindings &bindings,
                                           const TextFormatOptions &options) {
  const auto verified = verify_module(module, bindings);
  if (!verified)
    return failure(verified.error());
  std::ostringstream out;
  // Inspection output is deterministic across host locales. It is a view of
  // the verified module, not a text assembler or a replacement wire format.
  out.imbue(std::locale::classic());
  out << "; ReEmotion PS2 IR text v3 (wire 3."
      << module_wire_minor(module.image) << ")\n"
      << "module @m" << module.id
      << " [unit=ee, address_bits=32, source_bits=32, semantic_profile="
      << module.semantic_profile_id
      << ", timing_profile=" << module.timing_profile_id
      << ", required_features=" << module.required_features
      << ", source_image=@image" << module.image.id << ", entry=";
  if (module.has_entry)
    hex32(out, module.entry_pc);
  else
    out << "none";
  out << "] {\n";
  constexpr char hex[] = "0123456789abcdef";
  out << "  image @image" << module.image.id << " {\n";
  for (std::size_t i = 0; i < module.image.regions.size(); ++i) {
    const auto &region = module.image.regions[i];
    out << "    region @r" << i << " [address=";
    hex32(out, region.guest_start);
    out << ", physical=";
    hex32(out, region.physical_address);
    out << ", initialized=" << region.byte_count
        << ", memory=" << region.memory_size
        << ", zero_fill=" << region.memory_size - region.byte_count
        << ", flags=" << region.flags << ", alignment=" << region.alignment;
    if (region.installation == SourceInstallation::guest_copy) {
      out << ", installation=guest_copy, copy_source=";
      hex32(out, region.copy_source);
    }
    out << "] {\n";
    // Suppressing rows only changes presentation: the module still owns all
    // initialized bytes and serialization continues to include them.
    if (!options.include_data && region.byte_count != 0)
      out << "      ; data omitted (" << region.byte_count
          << " initialized bytes)\n";
    for (std::size_t offset = 0;
         options.include_data && offset < region.byte_count; offset += 32) {
      out << "      data [address=";
      hex32(out, region.guest_start + static_cast<std::uint32_t>(offset));
      out << ", image_offset=" << region.image_offset + offset
          << "] = bytes \"";
      const auto count = std::min<std::size_t>(32, region.byte_count - offset);
      // Escape every byte unambiguously, including embedded NUL and non-ASCII.
      // A printable string is still initialization data at a guest address.
      for (std::size_t j = 0; j < count; ++j) {
        const auto value = std::to_integer<unsigned>(
            module.image.bytes[region.image_offset + offset + j]);
        if (value == '\n')
          out << "\\n";
        else if (value == '\r')
          out << "\\r";
        else if (value == '\t')
          out << "\\t";
        else if (value == '"')
          out << "\\\"";
        else if (value == '\\')
          out << "\\\\";
        else if (value >= 0x20 && value <= 0x7e)
          out << static_cast<char>(value);
        else
          out << "\\x" << hex[value >> 4] << hex[value & 15];
      }
      out << "\"\n";
    }
    out << "    }\n";
  }
  out << "  }\n";
  for (std::size_t i = 0; i < module.source_spans.size(); ++i) {
    // Dependencies refer to owned image offsets, while PCs name guest storage.
    // Printing both helps inspect code validity without reopening the ELF.
    const auto &span = module.source_spans[i];
    out << "  source_span @s" << i << " [pc=";
    hex32(out, span.guest_start);
    out << ", bytes=" << span.byte_count
        << ", image_offset=" << span.image_offset << ", crc32c=";
    hex32(out, span.digest);
    out << "]\n";
  }
  for (const auto &block : module.blocks) {
    // Show canonical ownership order, not an inferred native CFG. Explicit
    // control operands and PCs determine execution across these records.
    out << "\n  block %b" << block.id << " [pc=";
    hex32(out, block.first_guest_pc);
    out << ", first=" << block.first_instruction
        << ", count=" << block.instruction_count << ", deps=[";
    for (std::size_t i = 0; i < block.source_span_count; ++i) {
      if (i)
        out << ", ";
      out << "@s" << block.first_source_span + i;
    }
    out << "]]:\n";
    for (std::size_t i = block.first_instruction;
         i < std::size_t(block.first_instruction) + block.instruction_count;
         ++i) {
      const auto &instruction = module.instructions[i];
      out << "    ee." << ps2::ee_mnemonic(instruction.opcode) << ' ';
      for (std::size_t j = 0; j < instruction.operand_count; ++j) {
        if (j)
          out << ", ";
        operand_text(out, instruction.operands[j]);
      }
      out << " [pc=";
      hex32(out, instruction.guest_pc);
      out << ", word=";
      hex32(out, static_cast<std::uint32_t>(instruction.source_encoding));
      out << ", cost=" << instruction.cost_key << "]\n";
    }
  }
  out << "}\n";
  return out.str();
}
} // namespace reemotion::ir
