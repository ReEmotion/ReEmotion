#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
namespace reemotion::aot {
Result<std::vector<std::byte>, CodegenError> compile_module_to_object(
    const ir::Module &source, const LoweringOptions &options,
    const ir::ProfileBindings &bindings, std::span<const ps2::VuBlock> blocks,
    std::span<const iop::Module> iop,
    std::span<const ir::Module> additional_ee) {
  // Inspection callers can still request one ET_REL. Normalization is our own
  // relocation-preserving operation, with no second LLVM optimization pass.
  auto objects = compile_module_to_objects(source, options, bindings, blocks,
                                           iop, additional_ee);
  if (!objects)
    return failure(objects.error());
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &object : *objects)
    inputs.emplace_back(object);
  auto merged = merge_relocatable_objects(inputs);
  if (!merged)
    return failure(
        CodegenError{CodegenErrorKind::llvm, 0, merged.error().message});
  return std::move(*merged);
}
} // namespace reemotion::aot
