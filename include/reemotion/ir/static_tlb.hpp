#pragma once
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/runtime/static_mapping.hpp"
namespace reemotion::ir {
struct TlbAnalysisOptions {
  std::uint32_t step_limit = 100000, call_limit = 32, write_limit = 256;
};
struct TlbAnalysisError {
  std::uint32_t guest_pc;
  std::string message;
};
// Requires verified canonical operands and owned startup bytes. Pure bounded
// analysis: never invokes devices, HLE, LLVM or guest code; errors report the
// instruction that prevented proving a single static initialization path.
[[nodiscard]] Result<runtime::StaticMappingPlan, TlbAnalysisError>
analyze_static_tlb(const Module &, const TlbAnalysisOptions & = {});
} // namespace reemotion::ir
