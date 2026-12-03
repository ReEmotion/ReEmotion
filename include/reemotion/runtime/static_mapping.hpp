#pragma once
#include "reemotion/runtime/mapping_abi.h"
#include "reemotion/support/result.hpp"
#include <span>
#include <vector>
namespace reemotion::runtime {
struct MappingStage {
  std::vector<ReEmotionMappingRangeV1> ranges;
};
struct StaticMappingPlan {
  std::uint32_t profile = 1;
  std::vector<MappingStage> stages;
  std::vector<ReEmotionMappingStepV1> steps;
};
// Compiler startup policy only; package readers require explicitly encoded
// tables and must not substitute this profile for missing input.
[[nodiscard]] StaticMappingPlan default_static_mapping_plan();
[[nodiscard]] std::uint64_t mapping_identity(const StaticMappingPlan &);
[[nodiscard]] Result<void> validate_static_mapping(const StaticMappingPlan &);
[[nodiscard]] Result<MappingStage>
apply_static_tlb(const MappingStage &, const ReEmotionMappingStepV1 &);
// Reconstruct the active address space from indexed writes and ASID changes.
// The supplied step has not yet been appended to the plan.
[[nodiscard]] Result<MappingStage>
apply_static_mapping_step(const StaticMappingPlan &,
                          const ReEmotionMappingStepV1 &);
// Owns C table adapters, not the plan; the plan must remain immutable and both
// must outlive execution. Noncopyable
// because the public cursor points into adapters owned by this object.
class MappingBinding {
  std::vector<ReEmotionMappingStageV1> stages_;

public:
  ReEmotionMappingStateV1 state{};
  explicit MappingBinding(const StaticMappingPlan &,
                          std::uint64_t identity = 0);
  MappingBinding(const MappingBinding &) = delete;
  MappingBinding &operator=(const MappingBinding &) = delete;
};
} // namespace reemotion::runtime
