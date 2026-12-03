#pragma once
#include "reemotion/ps2/vu_decode.hpp"
#include <vector>
namespace reemotion::ps2 {
enum class VuTerminator { next, branch, end };
// A block owns exactly the MicroMem bytes it depends on, including a
// terminating branch/E delay pair. DataMem and unrelated MicroMem bytes are not
// hash inputs.
struct VuBlock {
  VuUnit unit = VuUnit::vu0;
  std::uint32_t micro_pc{}, crc32c{};
  std::vector<std::byte> bytes;
  std::vector<VuPair> pairs;
  VuTerminator terminator = VuTerminator::next;
  std::vector<std::uint32_t> successors;
};
// Unknown targets are reported as boundaries; already discovered blocks remain
// usable. A discovered graph is not proof of complete program coverage.
struct VuBlockGraph {
  std::vector<VuBlock> blocks;
  std::vector<VuDecodeError> boundaries;
};
[[nodiscard]] bool vu_is_control(std::uint32_t opcode) noexcept;
[[nodiscard]] std::uint32_t vu_crc32c(std::span<const std::byte>) noexcept;
// Empty known mask means every byte is available. Slots belong to their branch
// even when a leader independently permits ordinary entry at the slot address.
// Inputs are borrowed during construction; the result owns bytes and pairs.
// A nonempty known mask must cover MicroMem, and unknown bytes stop discovery.
[[nodiscard]] Result<VuBlock, VuDecodeError>
build_vu_block(std::span<const std::byte> micro, std::uint32_t entry,
               std::span<const std::uint32_t> leaders = {},
               std::span<const std::uint8_t> known = {},
               VuUnit unit = VuUnit::vu0);
// Follow known successors without unrolling cycles. An unknown indirect target
// leaves a boundary; it does not discard blocks reached by proven edges.
[[nodiscard]] Result<VuBlockGraph, VuDecodeError>
discover_vu_blocks(std::span<const std::byte> micro, std::uint32_t entry,
                   std::span<const std::uint8_t> known = {});
} // namespace reemotion::ps2
