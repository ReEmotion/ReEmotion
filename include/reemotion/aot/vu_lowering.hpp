#pragma once
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/aot/vu_discovery.hpp"

namespace reemotion::aot {
// Collect owned, content-deduplicated blocks from bounded EE upload discovery.
// Unknown paths remain runtime fallback work, not compilation failures.
[[nodiscard]] Result<std::vector<ps2::VuBlock>, LoweringError>
discover_vu0_blocks(const ir::Module &, const VuDiscoveryOptions & = {});
// Merge EE and supplied domain-tagged VU0/VU1 blocks before optimization.
// Inputs are borrowed only for this call; each block is revalidated against
// its owned source bytes.
[[nodiscard]] Result<std::string, LoweringError>
lower_module_with_vu_to_llvm(const ir::Module &, std::span<const ps2::VuBlock>,
                             const LoweringOptions & = {},
                             const ir::ProfileBindings & = {},
                             std::span<const ir::Module> additional_ee = {});
// VU-only output uses experimental signature9 per block: micro*, data*,
// state-v7*, pair_limit, reply*. No guest execution occurs here.
[[nodiscard]] Result<std::string, LoweringError>
lower_vu0_kernels_to_llvm(const ir::Module &, const LoweringOptions & = {},
                          const VuDiscoveryOptions & = {});
[[nodiscard]] Result<std::vector<std::byte>, CodegenError>
compile_vu0_kernels_to_object(const ir::Module &, const LoweringOptions & = {},
                              const VuDiscoveryOptions & = {});
} // namespace reemotion::aot
