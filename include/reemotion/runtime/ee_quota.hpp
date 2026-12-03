#pragma once
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include <cstdint>

namespace reemotion::runtime {
// Shared interpreter-side form of the C seed's quota protocol. Only the
// execution owner calls this; a failure after acceptance is terminal.
// cost is newly committed work in eighth-tick (fp8) units. Below the boundary,
// Completed needs no provider call. At/after it, the provider must advance the
// boundary and preserve the borrowed memory/mapping identity and stage.
// HostFailure before acceptance leaves cost unchanged; after acceptance the
// counter is retained, so callers must unwind rather than retry this prefix.
inline std::uint32_t consume_ee_cost(ReEmotionMachineV1 &machine,
                                     std::uint64_t cost,
                                     decltype(&reemotion_ee_clock_v2) clock) {
  if (machine.reserved || !machine.ee_next_boundary_fp8 ||
      cost > UINT64_MAX - machine.ee_cost_fp8)
    return REEMOTION_RUNTIME_HOST_FAILURE;
  machine.ee_cost_fp8 += cost;
  if (machine.ee_cost_fp8 < machine.ee_next_boundary_fp8)
    return REEMOTION_RUNTIME_COMPLETED;
  auto *view = machine.memory;
  auto *mapping = view ? view->mapping : nullptr;
  const auto identity = mapping ? mapping->identity : 0;
  const auto phase = mapping ? mapping->stage : 0;
  if (!clock || clock(&machine) ||
      machine.ee_next_boundary_fp8 <= machine.ee_cost_fp8 ||
      machine.memory != view || (view && view->mapping != mapping) ||
      (mapping && (mapping->identity != identity || mapping->stage != phase)))
    return REEMOTION_RUNTIME_HOST_FAILURE;
  return REEMOTION_RUNTIME_COMPLETED;
}
} // namespace reemotion::runtime
