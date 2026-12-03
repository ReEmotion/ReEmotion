#pragma once
#include "reemotion/runtime/iop_abi.h"
#include "reemotion/support/result.hpp"

namespace reemotion::iop {
// Executes one already-fetched instruction. Fetch/permission, import gates and
// scheduling belong to the owner, never to a memory callback.
std::uint32_t execute_word(ReEmotionIopMachineV1 &, ReEmotionIopCpuV1 &,
                           std::uint32_t word);
} // namespace reemotion::iop
