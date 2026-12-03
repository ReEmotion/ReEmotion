#pragma once

#include "reemotion/aot/ps2_elf.hpp"
#include "reemotion/ps2/ee_decode.hpp"
#include "reemotion/runtime/guest_image.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace reemotion::ir {

inline constexpr std::size_t max_module_bytes = 256U * 1024U * 1024U;
inline constexpr std::size_t max_instruction_count = 1U << 20;
inline constexpr std::size_t max_source_regions = 65535;
inline constexpr std::uint16_t wire_major = 3, wire_minor = 0;
inline constexpr std::size_t wire_header_bytes = 144,
                             wire_source_span_bytes = 24;
inline constexpr std::uint64_t installed_source_feature = 1ULL << 5;
using SourceDigest = std::uint32_t;

enum class Unit : std::uint8_t {
  ee = 1,
  iop = 2,
  vu0_micro = 3,
  vu1_micro = 4
};
struct Operand {
  ps2::OperandKind kind{};
  ps2::RegisterBank bank{};
  std::uint16_t index{}, width{};
  std::uint8_t lane_mask{};
  std::uint64_t value{};
  bool operator==(const Operand &) const = default;
};
// Canonical guest semantics, not a host instruction or an SSA operation.
// cost_key selects a cost category; it is not an elapsed-cycle counter.
struct GuestInstruction {
  ps2::EeOpcode opcode{};
  std::uint32_t guest_pc{}, cost_key{};
  std::uint64_t source_encoding{};
  std::array<Operand, 4> operands{};
  std::uint16_t operand_count{};
  Unit unit = Unit::ee;
  std::uint8_t source_bytes = 4;
};
// Indices refer to Module-owned arrays. Array order describes storage, while
// guest PCs and control-transfer operands determine execution order.
struct Block {
  std::uint32_t id{}, first_instruction{}, instruction_count{},
      first_guest_pc{};
  std::uint32_t first_source_span{}, source_span_count{};
};
// Instruction dependency bytes, including a branch's independently stored slot.
// image_offset addresses SourceImage::bytes, never an offset in the input ELF.
struct SourceSpan {
  std::uint32_t guest_start{}, byte_count{};
  std::uint64_t image_offset{};
  SourceDigest digest{};
};
enum class SourceInstallation : std::uint32_t { startup = 0, guest_copy = 1 };
// guest_copy bytes describe expected later contents, never startup RAM
// installation.
struct SourceRegion {
  std::uint32_t guest_start{}, byte_count{};
  std::uint64_t image_offset{};
  std::uint32_t memory_size{}, flags = 7, alignment = 1, physical_address{};
  SourceInstallation installation = SourceInstallation::startup;
  std::uint32_t copy_source{};
};
struct SourceImage {
  // Initialized slices partition bytes in region order. memory_size can exceed
  // byte_count; no allocation for those zero-fill tails belongs to this object.
  std::uint64_t id = 1;
  std::vector<std::byte> bytes;
  std::vector<SourceRegion> regions;
  std::optional<support::MemoryHash128> elf_hash;
  bool runtime_capture{};
  bool relocatable{};
};
[[nodiscard]] std::uint16_t
module_wire_minor(const SourceImage &image) noexcept;
// Owns instructions and initialization bytes so lowering and fallback do not
// need the original ELF. Parsing these records does not allocate guest RAM.
struct Module {
  std::uint32_t id = 1;
  Unit unit = Unit::ee;
  std::uint8_t address_bits = 32;
  std::uint16_t source_bits = 32;
  std::uint32_t semantic_profile_id = 1, timing_profile_id = 1;
  std::uint64_t required_features{};
  bool has_entry{};
  std::uint32_t entry_pc{};
  SourceImage image;
  std::vector<Block> blocks;
  std::vector<GuestInstruction> instructions;
  std::vector<SourceSpan> source_spans;
};

// Offline/startup adapter only. The returned payload borrows
// Module.image.bytes; no decoded instruction records are copied into the
// package description.
[[nodiscard]] Result<runtime::GuestImage, runtime::GuestImageError>
describe_guest_image(const Module &);

// Caller/manifest bindings, not a global registry or an execution capability
// claim.
struct ProfileBindings {
  std::uint32_t module_id = 1, semantic_profile_id = 1, timing_profile_id = 1;
  std::uint64_t source_image_id = 1;
};
struct CodeRange {
  std::uint32_t guest_start{}, byte_count{};
};

enum class IrErrorKind {
  io,
  malformed,
  unsupported,
  bounds,
  resource_limit,
  source_mismatch
};
struct IrError {
  IrErrorKind kind;
  std::uint64_t offset;
  std::string message;
};
[[nodiscard]] const char *ir_error_name(IrErrorKind kind) noexcept;
[[nodiscard]] SourceDigest
source_digest(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] Result<GuestInstruction, IrError>
lift_instruction(const ps2::DecodedInstruction &instruction);
// Input adapters supply owned bytes and explicitly classified instruction
// ranges.
[[nodiscard]] Result<Module, IrError>
lift_image(SourceImage image, std::uint32_t entry,
           std::span<const CodeRange> code,
           const ProfileBindings &bindings = {});
[[nodiscard]] Result<Module, IrError>
lift_elf(const aot::Ps2Elf &elf, const ProfileBindings &bindings = {});
// Check schemas, original encodings, owned bytes and dependency mappings only.
// Success does not imply backend opcode support, reachability or execution.
[[nodiscard]] Result<void, IrError>
verify_module(const Module &module, const ProfileBindings &bindings = {});
// Stable human-readable inspection format; no SSA or LLVM IR execution claim.
struct TextFormatOptions {
  bool include_data = true;
};
[[nodiscard]] Result<std::string, IrError>
format_module(const Module &module, const ProfileBindings &bindings = {},
              const TextFormatOptions &options = {});
[[nodiscard]] Result<std::vector<std::byte>, IrError>
serialize_module(const Module &module, const ProfileBindings &bindings = {});
[[nodiscard]] Result<Module, IrError>
parse_module(std::span<const std::byte> bytes,
             const ProfileBindings &bindings = {});
[[nodiscard]] Result<Module, IrError>
read_module(const std::filesystem::path &path,
            const ProfileBindings &bindings = {});

} // namespace reemotion::ir
