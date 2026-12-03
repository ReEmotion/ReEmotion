#pragma once
#include "reemotion/aot/llvm_lowering.hpp"

namespace reemotion::test {
// Ordinary semantic/Runtime fixtures use one compiler worker. Tests of the
// compiler's own parallel execution call the public API directly with explicit
// thread counts instead of going through these fixture helpers.
inline aot::LoweringOptions
compiler_options(aot::LoweringOptions options = {}) {
  options.threads = 1;
  return options;
}

inline auto compile_object(const ir::Module &module,
                           aot::LoweringOptions options = {},
                           const ir::ProfileBindings &bindings = {},
                           std::span<const ps2::VuBlock> vu = {},
                           std::span<const iop::Module> iop = {},
                           std::span<const ir::Module> additional = {}) {
  return aot::compile_module_to_object(module, compiler_options(options),
                                       bindings, vu, iop, additional);
}

inline auto compile_objects(const ir::Module &module,
                            aot::LoweringOptions options = {},
                            const ir::ProfileBindings &bindings = {},
                            std::span<const ps2::VuBlock> vu = {},
                            std::span<const iop::Module> iop = {},
                            std::span<const ir::Module> additional = {}) {
  return aot::compile_module_to_objects(module, compiler_options(options),
                                        bindings, vu, iop, additional);
}
} // namespace reemotion::test
