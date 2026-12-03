#include "mapping_test_view.hpp"
#pragma once
#include "reemotion/loader/host_loader.hpp"

// Isolated semantic snippets do not pace. The provider is still explicit so
// loader tests exercise the same required import as production packages.
inline uint32_t test_clock_v2(ReEmotionMachineV1 *machine) {
  if (!machine || machine->ee_cost_fp8 == UINT64_MAX)
    return 4;
  machine->ee_next_boundary_fp8 = UINT64_MAX;
  return 0;
}

// Each invocation owns its Machine; tests still provide explicit backing and
// HLE lifetimes. Empty backing is sufficient for register-only snippets.
inline uint32_t invoke_entry(reemotion::runtime::NativeEntryV1 entry,
                             ReEmotionMemoryViewV1 *view,
                             ReEmotionEeContextV1 *context,
                             ReEmotionHleMachine *hle = nullptr) {
  TestMemoryView empty{};
  ReEmotionMachineV1 machine{
      view ? view : &empty, hle, 0, UINT64_MAX, nullptr, 0, nullptr, 0};
  return entry(&machine, context);
}
