#include "reemotion/ir/ps2_ir.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <unordered_set>

namespace reemotion::ir {
namespace {
using O = ps2::EeOpcode;
bool control_transfer(O opcode) noexcept {
  return ps2::ee_has_delay_slot(opcode);
}
std::uint32_t cost_key(O opcode) noexcept {
  // These are semantic cost categories, not measured cycles. Backends preserve
  // the keys without inventing an EE timing model from their numeric values.
  if (opcode == O::LB || opcode == O::LW || opcode == O::SB ||
      opcode == O::SW || opcode == O::LDL || opcode == O::LDR ||
      opcode == O::LWL || opcode == O::LWR || opcode == O::SDL ||
      opcode == O::SDR || opcode == O::SWL || opcode == O::SWR ||
      opcode == O::LWU || opcode == O::LBU || opcode == O::LH ||
      opcode == O::LHU || opcode == O::LD || opcode == O::SD ||
      opcode == O::SH || opcode == O::LQ || opcode == O::SQ ||
      opcode == O::LWC1 || opcode == O::SWC1 || opcode == O::LQC2 ||
      opcode == O::SQC2)
    return 2;
  if (opcode == O::DI || opcode == O::EI || opcode == O::ERET ||
      opcode == O::SYSCALL || opcode == O::BREAK || ps2::ee_is_trap(opcode) ||
      opcode == O::MFC0 || opcode == O::MTC0 || opcode == O::SYNC_L ||
      opcode == O::SYNC_P || opcode == O::CACHE || opcode == O::TLBWI)
    return 4;
  if (opcode == O::CFC2 || opcode == O::CTC2 || opcode == O::QMFC2 ||
      opcode == O::QMTC2 || ps2::ee_is_vu_macro(opcode) ||
      opcode == O::VCALLMS || opcode == O::VCALLMSR)
    return 6;
  if (ps2::ee_is_cop1(opcode) && !control_transfer(opcode))
    return 5;
  return control_transfer(opcode) ? 3 : 1;
}
Operand operand(const ps2::Operand &input) noexcept {
  return {input.kind,  input.bank,      input.index,
          input.width, input.lane_mask, input.value};
}
using Regions = std::vector<const SourceRegion *>;
Result<Regions, IrError> region_index(const SourceImage &image) {
  if (image.bytes.size() > max_module_bytes ||
      image.regions.size() > max_source_regions)
    return failure(IrError{IrErrorKind::resource_limit, 0,
                           "Source image exceeds resource limits"});
  if (image.id == 0)
    return failure(
        IrError{IrErrorKind::malformed, 0, "Source image ID must be nonzero"});
  Regions regions;
  // Keep the Module's region order unchanged for deterministic serialization.
  // A separate pointer index supplies address lookup without moving payloads
  // or invalidating image offsets stored in dependency records.
  // Image offsets partition owned initialized bytes; guest addresses describe
  // a separate address space that also includes each region's zero-fill tail.
  std::uint64_t next_image_offset = 0;
  for (const auto &region : image.regions) {
    if (region.memory_size == 0 || region.byte_count > region.memory_size ||
        (region.installation != SourceInstallation::startup &&
         region.installation != SourceInstallation::guest_copy) ||
        (region.installation == SourceInstallation::startup &&
         region.copy_source != 0) ||
        (region.flags & ~7U) || region.alignment == 0 ||
        (region.alignment & (region.alignment - 1)) ||
        std::uint64_t(region.guest_start) + region.memory_size > (1ULL << 32) ||
        region.image_offset > image.bytes.size() ||
        region.byte_count > image.bytes.size() - region.image_offset)
      return failure(IrError{IrErrorKind::bounds, region.image_offset,
                             "Invalid initialized source region"});
    if (region.image_offset != next_image_offset)
      return failure(
          IrError{IrErrorKind::malformed, region.image_offset,
                  "Image regions must partition initialized bytes in order"});
    next_image_offset += region.byte_count;
    regions.push_back(&region);
  }
  if (next_image_offset != image.bytes.size())
    return failure(IrError{IrErrorKind::malformed, next_image_offset,
                           "Initialization image contains unowned bytes"});
  std::sort(regions.begin(), regions.end(),
            [](auto a, auto b) { return a->guest_start < b->guest_start; });
  // Check full guest allocations, including zero-fill, rather than just file
  // bytes. Two regions cannot claim the same future guest storage.
  for (std::size_t i = 1; i < regions.size(); ++i)
    if (std::uint64_t(regions[i - 1]->guest_start) +
            regions[i - 1]->memory_size >
        regions[i]->guest_start)
      return failure(
          IrError{IrErrorKind::malformed, 0, "Guest source regions overlap"});
  for (const auto *region : regions) {
    if (region->installation != SourceInstallation::guest_copy)
      continue;
    // A discovered upload records expected bytes, not another startup install.
    // Require an initialized source so the guest copy remains independently
    // verifiable after the input ELF has been discarded.
    const auto source = std::find_if(
        regions.begin(), regions.end(), [&](const auto *candidate) {
          return candidate->installation == SourceInstallation::startup &&
                 region->copy_source >= candidate->guest_start &&
                 std::uint64_t(region->copy_source) + region->byte_count <=
                     std::uint64_t(candidate->guest_start) +
                         candidate->byte_count;
        });
    if (!region->byte_count || region->byte_count != region->memory_size ||
        source == regions.end())
      return failure(IrError{
          IrErrorKind::source_mismatch, region->image_offset,
          "Guest-copy source must be wholly initialized startup bytes"});
    const auto offset =
        (*source)->image_offset + region->copy_source - (*source)->guest_start;
    if (!std::equal(image.bytes.begin() + region->image_offset,
                    image.bytes.begin() + region->image_offset +
                        region->byte_count,
                    image.bytes.begin() + offset))
      return failure(
          IrError{IrErrorKind::source_mismatch, region->image_offset,
                  "Guest-copy expected bytes differ from their source"});
  }
  return regions;
}
const SourceRegion *containing(const Regions &regions, std::uint32_t pc,
                               std::uint32_t size) {
  // Instruction dependencies require file-backed bytes. A zero-fill tail has
  // guest storage but cannot supply an original instruction encoding here.
  auto it = std::upper_bound(regions.begin(), regions.end(), pc,
                             [](std::uint32_t value, auto region) {
                               return value < region->guest_start;
                             });
  if (it == regions.begin())
    return nullptr;
  const auto *region = *--it;
  return std::uint64_t(pc) + size <=
                 std::uint64_t(region->guest_start) + region->byte_count
             ? region
             : nullptr;
}
Result<SourceSpan, IrError> make_span(const SourceImage &image,
                                      const Regions &regions, std::uint32_t pc,
                                      std::uint32_t size,
                                      bool checksum = true) {
  const auto *region = containing(regions, pc, size);
  if (!region)
    return failure(
        IrError{IrErrorKind::source_mismatch, 0,
                "Instruction dependency has no initialized source bytes"});
  const auto offset = region->image_offset + (pc - region->guest_start);
  const auto bytes =
      std::span(image.bytes).subspan(static_cast<std::size_t>(offset), size);
  return SourceSpan{pc, size, offset, checksum ? source_digest(bytes) : 0};
}
const SourceSpan *covering(const Module &module, const Block &block,
                           std::uint32_t pc) {
  // Search only this block's dependencies. Another block having matching bytes
  // is insufficient: validity must remain attached to the code being resumed.
  for (std::size_t i = block.first_source_span;
       i < std::size_t(block.first_source_span) + block.source_span_count;
       ++i) {
    const auto &span = module.source_spans[i];
    if (pc >= span.guest_start &&
        std::uint64_t(pc) + 4 <=
            std::uint64_t(span.guest_start) + span.byte_count)
      return &span;
  }
  return nullptr;
}
GuestInstruction canonical_instruction(const ps2::DecodedInstruction &decoded) {
  // Keep the original encoding alongside semantic operands. Independent loads
  // can validate the same source without the decoder's transient input span.
  GuestInstruction out;
  out.opcode = decoded.opcode;
  out.guest_pc = decoded.pc;
  out.cost_key = cost_key(out.opcode);
  out.source_encoding = decoded.word;
  out.operand_count = decoded.operand_count;
  for (std::size_t i = 0; i < out.operand_count; ++i)
    out.operands[i] = operand(decoded.operands[i]);
  return out;
}
} // namespace

std::uint16_t module_wire_minor(const SourceImage &image) noexcept {
  return image.elf_hash || image.runtime_capture || image.relocatable
             ? 1
             : wire_minor;
}

const char *ir_error_name(IrErrorKind kind) noexcept {
  switch (kind) {
  case IrErrorKind::io:
    return "io";
  case IrErrorKind::malformed:
    return "malformed";
  case IrErrorKind::unsupported:
    return "unsupported";
  case IrErrorKind::bounds:
    return "bounds";
  case IrErrorKind::resource_limit:
    return "resource_limit";
  case IrErrorKind::source_mismatch:
    return "source_mismatch";
  }
  return "unknown";
}
Result<GuestInstruction, IrError>
lift_instruction(const ps2::DecodedInstruction &input) {
  // Decode again rather than trusting a caller's opcode/operand combination.
  // The raw guest word is the authority for the canonical semantic record.
  const auto decoded = ps2::decode_ee_word(input.word, input.pc);
  if (!decoded)
    return failure(IrError{IrErrorKind::unsupported, 0,
                           std::string(decoded.error().message)});
  if (input.opcode != decoded->opcode ||
      input.operand_count != decoded->operand_count ||
      input.operands != decoded->operands)
    return failure(
        IrError{IrErrorKind::malformed, 0,
                "Decoded instruction does not match its source word"});
  return canonical_instruction(*decoded);
}

Result<void, IrError> verify_module(const Module &module,
                                    const ProfileBindings &bindings) {
  const auto &image = module.image;
  if (image.relocatable &&
      (!image.runtime_capture || image.regions.size() != 1 ||
       image.regions[0].guest_start || image.regions[0].image_offset ||
       image.regions[0].physical_address ||
       image.regions[0].byte_count != image.bytes.size() ||
       image.regions[0].memory_size != image.bytes.size() ||
       image.bytes.empty()))
    return failure(IrError{
        IrErrorKind::malformed, 0,
        "Relative EE source requires one canonical captured extent at zero"});
  if (module.id == 0 || module.image.id == 0 ||
      module.semantic_profile_id == 0 || module.timing_profile_id == 0)
    return failure(IrError{IrErrorKind::malformed, 0,
                           "Module/image/profile IDs must be nonzero"});
  if (module.id != bindings.module_id ||
      module.semantic_profile_id != bindings.semantic_profile_id ||
      module.timing_profile_id != bindings.timing_profile_id ||
      module.image.id != bindings.source_image_id)
    return failure(
        IrError{IrErrorKind::unsupported, 0,
                "Module profile or source-image binding is incompatible"});
  if (module.unit != Unit::ee || module.address_bits != 32 ||
      module.source_bits != 32)
    return failure(IrError{IrErrorKind::unsupported, 0,
                           "Only the EE32 source domain is implemented"});
  if (module.instructions.size() > max_instruction_count ||
      module.blocks.size() > module.instructions.size() ||
      module.source_spans.size() > 2 * module.instructions.size())
    return failure(IrError{IrErrorKind::resource_limit, 0,
                           "IR record counts exceed resource limits"});
  // Require the exact feature set produced by this frontend, not an arbitrary
  // subset. A reader cannot silently waive a required execution capability.
  if (module.required_features !=
      ((module.instructions.empty() ? 0ULL : 1ULL) |
       (std::any_of(image.regions.begin(), image.regions.end(),
                    [](const auto &r) {
                      return r.installation == SourceInstallation::guest_copy;
                    })
            ? installed_source_feature
            : 0ULL)))
    return failure(IrError{
        IrErrorKind::unsupported, 0,
        "IR requires features outside the implemented EE frontend subset"});
  // Estimate the serialized extent before decoding checks or large temporary
  // indices. Operand records, image bytes and alignment all count toward
  // the resource cap even when the C++ object itself fits in memory.
  std::uint64_t wire_bytes =
      wire_header_bytes + module.image.regions.size() * 40ULL +
      module.image.bytes.size() + module.blocks.size() * 32ULL +
      module.source_spans.size() * wire_source_span_bytes;
  for (const auto &instruction : module.instructions) {
    if (instruction.operand_count > instruction.operands.size())
      return failure(
          IrError{IrErrorKind::malformed, 0,
                  "Instruction operand count exceeds the implemented schema"});
    wire_bytes += 32 + instruction.operand_count * 16ULL;
  }
  wire_bytes = (wire_bytes + 7) & ~7ULL;
  if (wire_bytes > max_module_bytes)
    return failure(IrError{IrErrorKind::resource_limit, 0,
                           "IR module exceeds the wire byte limit"});
  const auto regions = region_index(image);
  if (!regions)
    return failure(regions.error());
  // Spans may overlap intentionally, notably branch-slot dependencies.
  // Each must independently map to owned bytes and match its digest.
  for (const auto &span : module.source_spans) {
    if ((span.guest_start & 3U) || (span.byte_count & 3U) ||
        span.byte_count == 0)
      return failure(IrError{IrErrorKind::malformed, span.image_offset,
                             "Source spans must contain aligned EE words"});
    const auto expected =
        make_span(image, *regions, span.guest_start, span.byte_count);
    if (!expected)
      return failure(expected.error());
    if (span.image_offset != expected->image_offset ||
        span.digest != expected->digest)
      return failure(IrError{IrErrorKind::source_mismatch, span.image_offset,
                             "Source span mapping or CRC32C digest mismatch"});
  }
  std::unordered_set<std::uint32_t> block_ids, pcs;
  // Establish ownership and bounds before validating instruction dependencies.
  // Validation reports the first error in the original input order.
  pcs.reserve(module.instructions.size());
  std::vector<const Block *> owners(module.instructions.size());
  std::size_t next = 0;
  for (const auto &block : module.blocks) {
    if (block.id == 0 || !block_ids.insert(block.id).second ||
        block.instruction_count == 0 || block.first_instruction != next ||
        next > module.instructions.size() ||
        block.instruction_count > module.instructions.size() - next)
      return failure(
          IrError{IrErrorKind::malformed, 0,
                  "Blocks must uniquely partition the instruction sequence"});
    if (block.first_guest_pc != module.instructions[next].guest_pc ||
        block.source_span_count == 0 ||
        block.first_source_span > module.source_spans.size() ||
        block.source_span_count >
            module.source_spans.size() - block.first_source_span)
      return failure(IrError{IrErrorKind::malformed, 0,
                             "Invalid block PC or source-span references"});
    for (std::size_t j = 0; j < block.instruction_count; ++j) {
      const auto &instruction = module.instructions[next + j];
      if ((instruction.guest_pc & 3U) ||
          !pcs.insert(instruction.guest_pc).second ||
          std::uint64_t(block.first_guest_pc) + j * 4 != instruction.guest_pc)
        return failure(
            IrError{IrErrorKind::malformed, 0,
                    "Duplicate, unaligned or nonsequential source PC"});
      owners[next + j] = &block;
    }
    next += block.instruction_count;
  }
  if (next != module.instructions.size())
    return failure(IrError{IrErrorKind::malformed, 0,
                           "Block partition does not own every instruction"});
  for (std::size_t index = 0; index < module.instructions.size(); ++index) {
    const auto &block = *owners[index];
    const auto j = index - block.first_instruction;
    const auto &instruction = module.instructions[index];
    if (instruction.unit != Unit::ee || instruction.source_bytes != 4 ||
        (instruction.source_encoding >> 32) != 0 ||
        instruction.operand_count > instruction.operands.size())
      return failure(
          IrError{IrErrorKind::malformed, 0,
                  "Invalid instruction domain, source width or operand count"});
    // Re-decode instead of trusting serialized opcode/operand claims.
    // Wire validation and instruction semantic validation are separate.
    const auto decoded = ps2::decode_ee_word(
        static_cast<std::uint32_t>(instruction.source_encoding),
        instruction.guest_pc);
    if (!decoded)
      return failure(IrError{decoded.error().kind ==
                                     ps2::DecodeErrorKind::unsupported_encoding
                                 ? IrErrorKind::unsupported
                                 : IrErrorKind::malformed,
                             0, decoded.error().message});
    if (instruction.opcode != decoded->opcode ||
        instruction.operand_count != decoded->operand_count ||
        instruction.cost_key != cost_key(instruction.opcode))
      return failure(IrError{IrErrorKind::malformed, 0,
                             "Instruction opcode, count or cost key "
                             "disagrees with its encoding"});
    for (std::size_t i = 0; i < instruction.operands.size(); ++i) {
      // Unused operand capacity must be canonical zero too; otherwise
      // hidden payload could survive a nominally equivalent round trip.
      const auto expected = i < decoded->operand_count
                                ? operand(decoded->operands[i])
                                : Operand{};
      if (instruction.operands[i] != expected)
        return failure(
            IrError{IrErrorKind::malformed, 0,
                    "IR operands disagree with the canonical source decode"});
    }
    const auto *code_region = containing(*regions, instruction.guest_pc, 4);
    // Executable permission is necessary but not a reachability proof.
    // The frontend distinguishes decoded candidates from code actually
    // exercised by an interpreter or native execution test.
    if (!code_region || !(code_region->flags & 1U))
      return failure(
          IrError{IrErrorKind::source_mismatch, 0,
                  "IR instruction is outside executable initialized memory"});
    const auto *span = covering(module, block, instruction.guest_pc);
    if (!span)
      return failure(IrError{IrErrorKind::source_mismatch, 0,
                             "Block dependencies do not cover an instruction"});
    const auto offset =
        span->image_offset + (instruction.guest_pc - span->guest_start);
    const auto bytes =
        std::span(image.bytes).subspan(static_cast<std::size_t>(offset), 4);
    std::uint32_t source_word = 0;
    for (unsigned i = 0; i < 4; ++i)
      source_word |= std::to_integer<std::uint32_t>(bytes[i]) << (8 * i);
    if (source_word != instruction.source_encoding)
      return failure(
          IrError{IrErrorKind::source_mismatch, offset,
                  "Instruction source word does not match image bytes"});
    if (control_transfer(instruction.opcode)) {
      // The slot is a separate instruction record, but its bytes also
      // belong to the branch's validity dependencies. It may have an
      // ordinary incoming edge independent of delayed execution.
      if (j + 1 != block.instruction_count)
        return failure(IrError{
            IrErrorKind::malformed, 0,
            "A control-transfer instruction must end its analysis block"});
      if (!covering(module, block, instruction.guest_pc + 4U))
        return failure(IrError{
            IrErrorKind::source_mismatch, 0,
            "Branch dependency is missing its delay-slot source bytes"});
    }
  }
  if (module.has_entry) {
    if ((module.entry_pc & 3U) || !pcs.contains(module.entry_pc))
      return failure(IrError{IrErrorKind::malformed, 96,
                             "Entry must reference an aligned IR instruction"});
    const auto *region = containing(*regions, module.entry_pc, 4);
    if (!region || !(region->flags & 1U) ||
        region->installation != SourceInstallation::startup)
      return failure(IrError{IrErrorKind::malformed, 96,
                             "Entry must lie in executable startup memory"});
  } else if (module.entry_pc != 0 || !module.instructions.empty()) {
    return failure(IrError{IrErrorKind::malformed, 96,
                           "A nonempty module requires its guest entry"});
  }
  return {};
}

Result<Module, IrError> lift_elf(const aot::Ps2Elf &elf,
                                 const ProfileBindings &bindings) {
  // Copy segment payloads into a compact owned image. Section/ELF offsets are
  // not preserved as image offsets; later dependencies address this new
  // storage.
  Module module;
  module.id = bindings.module_id;
  module.semantic_profile_id = bindings.semantic_profile_id;
  module.timing_profile_id = bindings.timing_profile_id;
  module.image.id = bindings.source_image_id;
  if (support::memory_hash_backend() != support::MemoryHashBackend::gxhash128)
    return failure(IrError{IrErrorKind::unsupported, 0,
                           "ELF identity requires host AES support"});
  module.image.elf_hash = support::memory_hash(elf.file_bytes());
  module.entry_pc = elf.header().entry;
  module.has_entry = true;
  for (std::size_t i = 0; i < elf.programs().size(); ++i) {
    // Package all loadable initialized data, including strings and original
    // code. Executable section candidates only determine what gets decoded.
    const auto &program = elf.programs()[i];
    if (program.type != 1 || program.memory_size == 0)
      continue;
    const auto payload = elf.program_data(i);
    if (!payload)
      return failure(IrError{IrErrorKind::bounds, program.offset,
                             payload.error().message});
    if (payload->size() > max_module_bytes - module.image.bytes.size())
      return failure(IrError{IrErrorKind::resource_limit, program.offset,
                             "Initialized source image is too large"});
    module.image.regions.push_back(
        {program.virtual_address, program.file_size, module.image.bytes.size(),
         program.memory_size, program.flags,
         program.alignment > 1 ? program.alignment : 1,
         program.physical_address});
    module.image.bytes.insert(module.image.bytes.end(), payload->begin(),
                              payload->end());
  }
  std::vector<CodeRange> code;
  // Candidate ranges select what to decode, not what to retain as guest data.
  // Unsupported candidate words fail lifting rather than dropping their
  // records.
  for (const auto &candidate : elf.code_candidates())
    code.push_back({candidate.guest_address, candidate.size});
  return lift_image(std::move(module.image), module.entry_pc, code, bindings);
}

Result<Module, IrError> lift_image(SourceImage image, std::uint32_t entry,
                                   std::span<const CodeRange> code,
                                   const ProfileBindings &bindings) {
  Module module;
  module.id = bindings.module_id;
  module.semantic_profile_id = bindings.semantic_profile_id;
  module.timing_profile_id = bindings.timing_profile_id;
  module.image = std::move(image);
  module.entry_pc = entry;
  module.has_entry = true;
  const auto regions = region_index(module.image);
  if (!regions)
    return failure(regions.error());
  std::set<std::size_t> boundaries{0};
  // These boundaries partition canonical records for analysis; they do not
  // select native entry points or define guest function calling conventions.
  // Transfers remain explicit opcode semantics for later consumers.
  std::map<std::uint32_t, std::size_t> pcs;
  std::size_t instruction_count = 0;
  for (const auto &candidate : code) {
    if ((candidate.guest_start & 3U) || (candidate.byte_count & 3U))
      return failure(
          IrError{IrErrorKind::malformed, candidate.guest_start,
                  "Code candidate must contain aligned complete EE words"});
    if (candidate.byte_count / 4 > max_instruction_count - instruction_count)
      return failure(IrError{IrErrorKind::resource_limit, candidate.guest_start,
                             "Too many instruction candidates"});
    boundaries.insert(instruction_count);
    if (candidate.byte_count == 0 ||
        std::uint64_t(candidate.guest_start) + candidate.byte_count >
            (1ULL << 32))
      return failure(IrError{IrErrorKind::bounds, candidate.guest_start,
                             "Invalid instruction range"});
    const auto *region =
        containing(*regions, candidate.guest_start, candidate.byte_count);
    if (!region || !(region->flags & 1U))
      return failure(
          IrError{IrErrorKind::source_mismatch, candidate.guest_start,
                  "Code range has no executable initialized backing"});
    const auto image_offset =
        region->image_offset + candidate.guest_start - region->guest_start;
    const auto count = candidate.byte_count / 4;
    for (std::uint32_t i = 0; i < count; ++i)
      if (!pcs.emplace(candidate.guest_start + i * 4, instruction_count + i)
               .second)
        return failure(IrError{IrErrorKind::malformed, image_offset + i * 4,
                               "Duplicate instruction candidate PC"});
    instruction_count += count;
  }
  module.instructions.reserve(instruction_count);
  // Validate every candidate range before decoding. The owned image and ranges
  // stay unchanged, so each instruction has the same checked backing here.
  for (const auto &candidate : code) {
    const auto *region =
        containing(*regions, candidate.guest_start, candidate.byte_count);
    const auto image_offset =
        region->image_offset + candidate.guest_start - region->guest_start;
    for (std::uint32_t offset = 0; offset < candidate.byte_count; offset += 4) {
      const auto pc = candidate.guest_start + offset;
      const auto at = image_offset + offset;
      const auto decoded = ps2::decode_ee_bytes(
          std::span(module.image.bytes).subspan(at, 4), pc);
      if (!decoded)
        return failure(
            IrError{IrErrorKind::unsupported, at,
                    std::string(ps2::decode_error_name(decoded.error().kind)) +
                        " at guest PC " + std::to_string(pc)});
      module.instructions.push_back(canonical_instruction(*decoded));
    }
  }
  // Analysis blocks end at the transfer itself. Lowering/interpreting delayed
  // execution must not infer that the next stored block is its successor.
  for (std::size_t i = 0; i < module.instructions.size(); ++i)
    if (control_transfer(module.instructions[i].opcode))
      boundaries.insert(i + 1);
  if (module.instructions.empty() || !pcs.contains(module.entry_pc))
    return failure(IrError{IrErrorKind::unsupported, 24,
                           "Entry has no supported IR instruction candidate"});
  boundaries.insert(pcs.find(module.entry_pc)->second);
  for (const auto &instruction : module.instructions) {
    if (control_transfer(instruction.opcode) && instruction.opcode != O::JR &&
        instruction.opcode != O::JALR) {
      // Direct targets split known candidates. An unknown/indirect target
      // stays a later execution boundary rather than a guessed instruction.
      const auto index = instruction.operand_count - 1;
      const auto it = pcs.find(
          static_cast<std::uint32_t>(instruction.operands[index].value));
      if (it != pcs.end())
        boundaries.insert(it->second);
    }
  }
  boundaries.insert(module.instructions.size());
  auto start = boundaries.begin();
  for (auto end = std::next(start); end != boundaries.end(); ++end, ++start) {
    const auto count = *end - *start;
    Block block{static_cast<std::uint32_t>(module.blocks.size() + 1),
                static_cast<std::uint32_t>(*start),
                static_cast<std::uint32_t>(count),
                module.instructions[*start].guest_pc,
                static_cast<std::uint32_t>(module.source_spans.size()),
                1};
    const auto primary =
        make_span(module.image, *regions, block.first_guest_pc,
                  static_cast<std::uint32_t>(count * 4), false);
    if (!primary)
      return failure(primary.error());
    module.source_spans.push_back(*primary);
    const auto &last = module.instructions[*end - 1];
    if (control_transfer(last.opcode)) {
      // Include slot bytes even if another block already owns its IR record;
      // changing the slot would also invalidate the compiled transfer.
      const auto slot =
          make_span(module.image, *regions, last.guest_pc + 4U, 4, false);
      if (!slot)
        return failure(slot.error());
      module.source_spans.push_back(*slot);
      ++block.source_span_count;
    }
    module.blocks.push_back(block);
  }
  for (auto &span : module.source_spans)
    span.digest =
        source_digest(std::span(module.image.bytes)
                          .subspan(span.image_offset, span.byte_count));
  module.required_features =
      1 |
      (std::any_of(module.image.regions.begin(), module.image.regions.end(),
                   [](const auto &r) {
                     return r.installation == SourceInstallation::guest_copy;
                   })
           ? installed_source_feature
           : 0ULL);
  const auto verified = verify_module(module, bindings);
  // No partial module escapes: all candidates, dependency digests and entry
  // ownership must agree before downstream interpretation or lowering.
  if (!verified)
    return failure(verified.error());
  return module;
}
} // namespace reemotion::ir
