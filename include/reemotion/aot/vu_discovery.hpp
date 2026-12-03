#pragma once

#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/ps2/vu_block.hpp"

namespace reemotion::aot {

struct VuProgramCandidate {
  std::uint32_t call_pc{}, micro_entry{};
  // Expected contents at the call, not startup initialization of MicroMem0.
  std::vector<std::byte> bytes;
  ir::SourceDigest digest{};
  std::vector<std::uint32_t> upload_pcs;
  // Observed call-site PCs, outermost first. No inferred function identities.
  std::vector<std::uint32_t> call_path;
  std::vector<ps2::VuBlock> blocks;
};
struct VuAnalysisBoundary {
  std::uint32_t guest_pc{};
  std::string message;
};
struct VuCallSite {
  // micro_entry is meaningful for immediate starts only. Register starts may
  // have several resolved byte addresses in entry_candidates.
  std::uint32_t guest_pc{}, micro_entry{};
  std::vector<std::uint32_t> predecessors;
  bool resolved = false;
  bool register_entry = false;
  std::vector<std::uint32_t> caller_pcs;
  std::vector<std::uint32_t> entry_candidates;
};
struct VuControlXref {
  std::uint32_t origin_pc{}, target_pc{};
  bool indirect = false, link = false;
  bool operator==(const VuControlXref &) const = default;
};
struct VuDiscovery {
  std::vector<VuCallSite> calls;
  std::vector<VuControlXref> control_xrefs;
  std::vector<VuProgramCandidate> programs;
  std::vector<VuAnalysisBoundary> boundaries;
  std::uint64_t analyzed_instructions{};
};
struct VuDiscoveryOptions {
  // Divide total instruction/reverse budgets in inventory order among the
  // first min(call_count,max_paths,max_instructions) calls.
  std::uint32_t max_instructions = 1U << 19;
  std::uint32_t max_paths = 64;
};
// Bounded, path-sensitive EE analysis. Unknown instructions/effects are
// boundaries, never invented values. Candidates require a runtime byte check
// before activation.
// Borrow the module only for this synchronous call; the report owns snapshots.
// Budget exhaustion is a reported boundary, not proof that no program exists.
[[nodiscard]] Result<VuDiscovery, ir::IrError>
discover_vu0_programs(const ir::Module &, const VuDiscoveryOptions & = {});
// Reuse a completed report for native blocks and diagnostics. Results own
// their bytes/pairs, ordered and deduplicated by micro-PC and complete bytes.
[[nodiscard]] std::vector<ps2::VuBlock> collect_vu0_blocks(const VuDiscovery &);
[[nodiscard]] std::string format_vu_discovery(const VuDiscovery &);

} // namespace reemotion::aot
