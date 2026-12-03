#include "reemotion/ir/ps2_ir.hpp"

#include <algorithm>
#include <fstream>

namespace reemotion::ir {
namespace {
constexpr std::array magic{
    std::byte{'R'}, std::byte{'E'}, std::byte{'P'}, std::byte{'S'},
    std::byte{'2'}, std::byte{'I'}, std::byte{'R'}, std::byte{0},
};
// Call sites validate complete enclosing records before reading any field.
std::uint64_t get(std::span<const std::byte> bytes, std::size_t at,
                  unsigned width) noexcept {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value |= std::to_integer<std::uint64_t>(bytes[at + i]) << (i * 8);
  return value;
}
void put(std::vector<std::byte> &bytes, std::size_t at, unsigned width,
         std::uint64_t value) noexcept {
  for (unsigned i = 0; i < width; ++i)
    bytes[at + i] = std::byte((value >> (i * 8)) & 255);
}
bool range(std::uint64_t at, std::uint64_t size, std::uint64_t end) noexcept {
  return at <= end && size <= end - at;
}
} // namespace

Result<std::vector<std::byte>, IrError>
serialize_module(const Module &module, const ProfileBindings &bindings) {
  // Never serialize a merely well-shaped object. Verification also ties every
  // operand and dependency to owned instruction bytes, so an accepted blob
  // carries enough information for interpretation without reopening an ELF.
  const auto verified = verify_module(module, bindings);
  if (!verified)
    return failure(verified.error());
  // Encode fixed little-endian fields, never the native layout of C++ records.
  const std::uint64_t blocks_offset =
      wire_header_bytes + module.image.regions.size() * 40ULL;
  const std::uint64_t instructions_offset =
      blocks_offset + module.blocks.size() * 32ULL;
  // Instruction records vary with operand count. Compute the complete stream
  // extent before allocation; the fixed tables then use absolute blob offsets,
  // while SourceSpan::image_offset remains relative to the initialization
  // image.
  auto spans_offset = instructions_offset;
  for (const auto &instruction : module.instructions)
    spans_offset += 32 + instruction.operand_count * 16ULL;
  const auto image_offset =
      spans_offset + module.source_spans.size() * wire_source_span_bytes;
  const auto identity_bytes = module.image.elf_hash ? 16ULL : 0ULL;
  const auto size =
      (image_offset + module.image.bytes.size() + identity_bytes + 7) & ~7ULL;
  // Zero-initialized padding/reserved fields make the wire representation
  // deterministic and let readers reject malformed extensions explicitly.
  if (size > max_module_bytes)
    return failure(IrError{IrErrorKind::resource_limit, 0,
                           "Serialized module exceeds the byte limit"});
  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  std::copy(magic.begin(), magic.end(), bytes.begin());
  put(bytes, 8, 2, wire_major);
  put(bytes, 10, 2, module_wire_minor(module.image));
  put(bytes, 12, 4, wire_header_bytes);
  put(bytes, 16, 8, size);
  put(bytes, 24, 4, module.id);
  put(bytes, 28, 1, static_cast<std::uint8_t>(module.unit));
  put(bytes, 29, 1, module.address_bits);
  put(bytes, 30, 2, module.source_bits);
  put(bytes, 32, 4, module.semantic_profile_id);
  put(bytes, 36, 4, module.timing_profile_id);
  put(bytes, 40, 8, module.required_features);
  put(bytes, 48, 4, module.blocks.size());
  put(bytes, 52, 4, module.instructions.size());
  put(bytes, 56, 8, blocks_offset);
  put(bytes, 64, 8, instructions_offset);
  put(bytes, 72, 8, spans_offset);
  put(bytes, 80, 4, module.source_spans.size());
  put(bytes, 84, 4,
      (module.image.runtime_capture ? 1 : 0) | (module.image.elf_hash ? 2 : 0) |
          (module.image.relocatable ? 4 : 0));
  put(bytes, 88, 8, module.image.id);
  put(bytes, 96, 4, module.entry_pc);
  put(bytes, 100, 4, module.has_entry ? 1 : 0);
  put(bytes, 104, 8, wire_header_bytes);
  put(bytes, 112, 4, module.image.regions.size());
  put(bytes, 116, 4, 40);
  put(bytes, 120, 8, image_offset);
  put(bytes, 128, 8, module.image.bytes.size());
  const auto digest = source_digest(module.image.bytes);
  put(bytes, 136, 4, digest);
  if (module.image.elf_hash) {
    const auto at = image_offset + module.image.bytes.size();
    put(bytes, 140, 4, at);
    put(bytes, at, 8, module.image.elf_hash->low64);
    put(bytes, at + 8, 8, module.image.elf_hash->high64);
  }
  std::size_t at = wire_header_bytes;
  for (const auto &region : module.image.regions) {
    // byte_count and memory_size remain distinct. Encoding the latter does not
    // allocate RAM or append synthetic BSS bytes to the owned initialization
    // data.
    put(bytes, at, 4, region.guest_start);
    put(bytes, at + 4, 4, region.memory_size);
    put(bytes, at + 8, 4, region.byte_count);
    put(bytes, at + 12, 4, region.flags);
    put(bytes, at + 16, 8, region.image_offset);
    put(bytes, at + 24, 4, region.alignment);
    put(bytes, at + 28, 4, region.physical_address);
    put(bytes, at + 32, 4, static_cast<std::uint32_t>(region.installation));
    put(bytes, at + 36, 4, region.copy_source);
    at += 40;
  }
  for (const auto &block : module.blocks) {
    put(bytes, at, 4, block.id);
    put(bytes, at + 4, 4, block.first_instruction);
    put(bytes, at + 8, 4, block.instruction_count);
    put(bytes, at + 16, 4, block.first_guest_pc);
    put(bytes, at + 24, 4, block.first_source_span);
    put(bytes, at + 28, 4, block.source_span_count);
    at += 32;
  }
  for (const auto &instruction : module.instructions) {
    // Only active operands have wire records. In-memory spare capacity was
    // checked as zero by verification and is not part of the disk
    // representation.
    const auto size_bytes = 32 + instruction.operand_count * 16U;
    put(bytes, at, 4, size_bytes);
    put(bytes, at + 4, 4, static_cast<std::uint32_t>(instruction.opcode));
    put(bytes, at + 8, 4, instruction.guest_pc);
    put(bytes, at + 12, 4, instruction.cost_key);
    put(bytes, at + 16, 8, instruction.source_encoding);
    put(bytes, at + 24, 2, instruction.operand_count);
    put(bytes, at + 26, 1, static_cast<std::uint8_t>(instruction.unit));
    put(bytes, at + 27, 1, instruction.source_bytes);
    for (std::size_t i = 0; i < instruction.operand_count; ++i) {
      const auto start = at + 32 + i * 16;
      const auto &operand = instruction.operands[i];
      put(bytes, start, 1, static_cast<std::uint8_t>(operand.kind));
      put(bytes, start + 1, 1, static_cast<std::uint8_t>(operand.bank));
      put(bytes, start + 2, 2, operand.index);
      put(bytes, start + 4, 2, operand.width);
      put(bytes, start + 6, 1, operand.lane_mask);
      put(bytes, start + 8, 8, operand.value);
    }
    at += size_bytes;
  }
  for (const auto &span : module.source_spans) {
    put(bytes, at, 4, span.guest_start);
    put(bytes, at + 4, 4, span.byte_count);
    put(bytes, at + 8, 8, span.image_offset);
    put(bytes, at + 16, 4, span.digest);
    at += wire_source_span_bytes;
  }
  std::copy(module.image.bytes.begin(), module.image.bytes.end(),
            bytes.begin() + static_cast<std::ptrdiff_t>(image_offset));
  return bytes;
}

Result<Module, IrError> parse_module(std::span<const std::byte> bytes,
                                     const ProfileBindings &bindings) {
  // Validate structural extents before allocating record vectors or decoding
  // scalars. The later semantic verifier assumes these ranges are already safe.
  if (bytes.size() > max_module_bytes)
    return failure(IrError{IrErrorKind::resource_limit, 0,
                           "IR input exceeds the byte limit"});
  if (bytes.size() < wire_header_bytes)
    return failure(IrError{IrErrorKind::bounds, bytes.size(),
                           "Truncated IR module header"});
  if (!std::equal(magic.begin(), magic.end(), bytes.begin()))
    return failure(IrError{IrErrorKind::malformed, 0, "Invalid PS2 IR magic"});
  const auto minor = get(bytes, 10, 2);
  // Exact wire matching avoids interpreting changed operand/layout rules as
  // the current schema. This is independent of host-container version policy.
  if (get(bytes, 8, 2) != wire_major || minor > 1)
    return failure(IrError{IrErrorKind::unsupported, 8,
                           "Unsupported PS2 IR wire version"});
  if (get(bytes, 12, 4) != wire_header_bytes ||
      get(bytes, 16, 8) != bytes.size() ||
      (minor ? (get(bytes, 84, 4) > 7 || !get(bytes, 84, 4))
             : get(bytes, 84, 4) != 0) ||
      (!minor && get(bytes, 140, 4) != 0))
    return failure(IrError{IrErrorKind::malformed, 12,
                           "Invalid IR header extent or reserved fields"});
  const auto block_count = get(bytes, 48, 4),
             instruction_count = get(bytes, 52, 4),
             span_count = get(bytes, 80, 4);
  if (instruction_count > max_instruction_count ||
      block_count > instruction_count || span_count > 2 * instruction_count)
    return failure(IrError{IrErrorKind::resource_limit, 48,
                           "IR table counts exceed resource limits"});
  const auto blocks_offset = get(bytes, 56, 8),
             instructions_offset = get(bytes, 64, 8),
             spans_offset = get(bytes, 72, 8);
  const auto region_count = get(bytes, 112, 4),
             image_offset = get(bytes, 120, 8), image_size = get(bytes, 128, 8);
  if (region_count > max_source_regions || image_size > max_module_bytes)
    return failure(IrError{IrErrorKind::resource_limit, 112,
                           "Initialization image exceeds resource limits"});
  if (get(bytes, 104, 8) != wire_header_bytes || get(bytes, 116, 4) != 40 ||
      get(bytes, 100, 4) > 1)
    return failure(IrError{IrErrorKind::malformed, 100,
                           "Invalid entry flags or region schema"});
  const auto identity_bytes = (get(bytes, 84, 4) & 2) ? 16ULL : 0ULL;
  if ((identity_bytes && get(bytes, 140, 4) != image_offset + image_size) ||
      (!identity_bytes && get(bytes, 140, 4)))
    return failure(IrError{IrErrorKind::bounds, 140,
                           "Invalid original ELF identity offset"});
  // Canonical adjacency forbids overlaps, hidden gaps and alternate layouts.
  // Fixed-width products are bounded by the count caps checked above.
  if (blocks_offset != wire_header_bytes + region_count * 40 ||
      instructions_offset != blocks_offset + block_count * 32 ||
      (spans_offset & 7) || spans_offset < instructions_offset ||
      !range(instructions_offset, 0, bytes.size()) ||
      !range(spans_offset, span_count * wire_source_span_bytes, bytes.size()) ||
      image_offset != spans_offset + span_count * wire_source_span_bytes ||
      !range(image_offset, image_size, bytes.size()) ||
      ((image_offset + image_size + identity_bytes + 7) & ~7ULL) !=
          bytes.size() ||
      instruction_count > (spans_offset - instructions_offset) / 32)
    return failure(IrError{IrErrorKind::bounds, 56,
                           "Invalid canonical IR table/stream layout"});
  for (std::size_t i =
           static_cast<std::size_t>(image_offset + image_size + identity_bytes);
       i < bytes.size(); ++i)
    if (bytes[i] != std::byte{0})
      return failure(IrError{IrErrorKind::malformed, i,
                             "Image alignment padding must be zero"});
  const auto image_bytes = bytes.subspan(static_cast<std::size_t>(image_offset),
                                         static_cast<std::size_t>(image_size));
  // CRC32C detects stale/corrupt image data; it is not an authenticity
  // guarantee.
  const auto expected_digest = source_digest(image_bytes);
  if (expected_digest != get(bytes, 136, 4))
    return failure(IrError{IrErrorKind::source_mismatch, 136,
                           "Initialization image CRC32C mismatch"});
  Module module;
  // Copy scalar metadata only after header and table layout checks. Enum casts
  // do not validate their domains; verify_module checks the reconstructed
  // model.
  module.entry_pc = static_cast<std::uint32_t>(get(bytes, 96, 4));
  module.has_entry = get(bytes, 100, 4) != 0;
  module.id = static_cast<std::uint32_t>(get(bytes, 24, 4));
  module.unit = static_cast<Unit>(get(bytes, 28, 1));
  module.address_bits = static_cast<std::uint8_t>(get(bytes, 29, 1));
  module.source_bits = static_cast<std::uint16_t>(get(bytes, 30, 2));
  module.semantic_profile_id = static_cast<std::uint32_t>(get(bytes, 32, 4));
  module.timing_profile_id = static_cast<std::uint32_t>(get(bytes, 36, 4));
  module.required_features = get(bytes, 40, 8);
  module.image.id = get(bytes, 88, 8);
  module.image.relocatable = (get(bytes, 84, 4) & 4) != 0;
  module.image.runtime_capture = (get(bytes, 84, 4) & 1) != 0;
  if (identity_bytes)
    module.image.elf_hash =
        support::MemoryHash128{get(bytes, image_offset + image_size, 8),
                               get(bytes, image_offset + image_size + 8, 8)};
  if (module.required_features & ~0x3fULL)
    return failure(IrError{IrErrorKind::malformed, 40,
                           "Reserved IR feature bits must be zero"});
  if (module.unit != Unit::ee || module.address_bits != 32 ||
      module.source_bits != 32 || module.id != bindings.module_id ||
      module.semantic_profile_id != bindings.semantic_profile_id ||
      module.timing_profile_id != bindings.timing_profile_id ||
      module.image.id != bindings.source_image_id)
    return failure(IrError{IrErrorKind::unsupported, 24,
                           "Incompatible domain or profile/image bindings"});
  // Take ownership now: source spans continue to work after input bytes or the
  // original executable are released. Region zero-fill stays metadata until
  // startup.
  module.image.bytes.assign(image_bytes.begin(), image_bytes.end());
  module.image.regions.reserve(static_cast<std::size_t>(region_count));
  for (std::size_t i = 0; i < region_count; ++i) {
    const auto at = wire_header_bytes + i * 40;
    module.image.regions.push_back(
        {static_cast<std::uint32_t>(get(bytes, at, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 8, 4)),
         get(bytes, at + 16, 8),
         static_cast<std::uint32_t>(get(bytes, at + 4, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 12, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 24, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 28, 4)),
         static_cast<SourceInstallation>(get(bytes, at + 32, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 36, 4))});
  }
  module.blocks.reserve(static_cast<std::size_t>(block_count));
  for (std::size_t i = 0; i < block_count; ++i) {
    const auto at = static_cast<std::size_t>(blocks_offset) + i * 32;
    if (get(bytes, at + 12, 4) || get(bytes, at + 20, 4))
      return failure(IrError{IrErrorKind::malformed, at,
                             "Block reserved fields must be zero"});
    module.blocks.push_back(
        {static_cast<std::uint32_t>(get(bytes, at, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 4, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 8, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 16, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 24, 4)),
         static_cast<std::uint32_t>(get(bytes, at + 28, 4))});
  }
  module.instructions.reserve(static_cast<std::size_t>(instruction_count));
  // Advance by each checked record length, not by a guessed opcode schema.
  // The count must exactly consume the stream; trailing data cannot be skipped
  // as an unknown extension and reappear in a subsequent round trip.
  auto cursor = instructions_offset;
  for (std::size_t i = 0; i < instruction_count; ++i) {
    if (!range(cursor, 32, spans_offset))
      return failure(
          IrError{IrErrorKind::bounds, cursor, "Truncated instruction header"});
    const auto at = static_cast<std::size_t>(cursor);
    const auto size = get(bytes, at, 4), count = get(bytes, at + 24, 2);
    if (count > GuestInstruction{}.operands.size() || size != 32 + count * 16 ||
        get(bytes, at + 28, 4))
      return failure(
          IrError{IrErrorKind::malformed, cursor,
                  "Invalid instruction extent, operand count or flags"});
    if (!range(cursor, size, spans_offset))
      return failure(IrError{IrErrorKind::bounds, cursor,
                             "Truncated instruction operands"});
    GuestInstruction instruction;
    instruction.opcode = static_cast<ps2::EeOpcode>(get(bytes, at + 4, 4));
    instruction.guest_pc = static_cast<std::uint32_t>(get(bytes, at + 8, 4));
    instruction.cost_key = static_cast<std::uint32_t>(get(bytes, at + 12, 4));
    instruction.source_encoding = get(bytes, at + 16, 8);
    instruction.operand_count = static_cast<std::uint16_t>(count);
    instruction.unit = static_cast<Unit>(get(bytes, at + 26, 1));
    instruction.source_bytes =
        static_cast<std::uint8_t>(get(bytes, at + 27, 1));
    for (std::size_t j = 0; j < count; ++j) {
      const auto start = at + 32 + j * 16;
      if (get(bytes, start + 7, 1))
        return failure(IrError{IrErrorKind::malformed, start + 7,
                               "Operand reserved byte must be zero"});
      instruction.operands[j] = {
          static_cast<ps2::OperandKind>(get(bytes, start, 1)),
          static_cast<ps2::RegisterBank>(get(bytes, start + 1, 1)),
          static_cast<std::uint16_t>(get(bytes, start + 2, 2)),
          static_cast<std::uint16_t>(get(bytes, start + 4, 2)),
          static_cast<std::uint8_t>(get(bytes, start + 6, 1)),
          get(bytes, start + 8, 8)};
    }
    module.instructions.push_back(instruction);
    cursor += size;
  }
  if (cursor != spans_offset)
    return failure(IrError{IrErrorKind::malformed, cursor,
                           "Instruction stream has unconsumed bytes"});
  module.source_spans.reserve(static_cast<std::size_t>(span_count));
  for (std::size_t i = 0; i < span_count; ++i) {
    const auto at =
        static_cast<std::size_t>(spans_offset) + i * wire_source_span_bytes;
    SourceSpan span{static_cast<std::uint32_t>(get(bytes, at, 4)),
                    static_cast<std::uint32_t>(get(bytes, at + 4, 4)),
                    get(bytes, at + 8, 8),
                    {}};
    if (get(bytes, at + 20, 4))
      return failure(IrError{IrErrorKind::malformed, at + 20,
                             "Source span reserved field must be zero"});
    span.digest = static_cast<std::uint32_t>(get(bytes, at + 16, 4));
    module.source_spans.push_back(span);
  }
  const auto verified = verify_module(module, bindings);
  if (!verified)
    return failure(verified.error());
  return module;
}
Result<Module, IrError> read_module(const std::filesystem::path &path,
                                    const ProfileBindings &bindings) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input)
    return failure(IrError{IrErrorKind::io, 0, "Cannot open PS2 IR module"});
  const auto size = input.tellg();
  // The file-size cap precedes allocation. A short read still fails even if
  // the prefix is a syntactically complete module: the input must be consumed
  // as one self-contained blob rather than silently accepting a changing file.
  if (size < 0)
    return failure(
        IrError{IrErrorKind::io, 0, "Cannot determine PS2 IR module size"});
  if (static_cast<std::uint64_t>(size) > max_module_bytes)
    return failure(IrError{IrErrorKind::resource_limit, 0,
                           "PS2 IR file exceeds the byte limit"});
  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char *>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!input || input.gcount() != static_cast<std::streamsize>(bytes.size()))
    return failure(
        IrError{IrErrorKind::io, 0, "Failed to read complete PS2 IR module"});
  return parse_module(bytes, bindings);
}
} // namespace reemotion::ir
