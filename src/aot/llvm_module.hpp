#pragma once
#include "reemotion/aot/llvm_lowering.hpp"
#include <llvm/IR/Module.h>
#include <llvm/Target/TargetMachine.h>

namespace reemotion::aot::detail {
Result<std::unique_ptr<llvm::Module>, LoweringError>
lower_ee_raw(const ir::Module &, llvm::LLVMContext &, const LoweringOptions &,
             const ir::ProfileBindings &,
             const runtime::StaticMappingPlan *mapping = nullptr);
Result<void, LoweringError> add_ee_images(llvm::Module &, const ir::Module &,
                                          const LoweringOptions &,
                                          std::span<const ir::Module>);
Result<std::unique_ptr<llvm::Module>, LoweringError>
lower_iop_raw(const iop::Module &, llvm::LLVMContext &,
              const LoweringOptions &);
Result<std::unique_ptr<llvm::Module>, LoweringError>
lower_vu_raw(unsigned, std::span<const ps2::VuBlock>, llvm::LLVMContext &,
             llvm::TargetMachine &);
Result<void, CodegenError> combine_guest_domain(llvm::Module &,
                                                std::unique_ptr<llvm::Module>);
Result<void, LoweringError>
partition_guest_functions(llvm::Module &, bool optimize_regions = true);
Result<void, LoweringError> optimize_module(llvm::Module &,
                                            llvm::TargetMachine &,
                                            LlvmOptimization,
                                            bool prelink = false);

// Text inspection: required transforms and bounded regions precede a single
// selected optimization pipeline. Object output uses serial ThinLTO instead.
// Returned IR still borrows the caller's LLVMContext.
Result<std::unique_ptr<llvm::Module>, LoweringError>
finish_llvm_module(llvm::Module &raw, llvm::TargetMachine &target,
                   const LoweringOptions &options);
} // namespace reemotion::aot::detail
