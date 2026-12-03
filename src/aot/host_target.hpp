#pragma once
#include "reemotion/aot/llvm_lowering.hpp"
#include <llvm/IR/IRBuilder.h>
#include <llvm/Target/TargetMachine.h>

namespace reemotion::aot::detail {
Result<std::unique_ptr<llvm::TargetMachine>, LoweringError> create_host_target(
    HostTarget target,
    llvm::CodeGenOptLevel level = llvm::CodeGenOptLevel::Default);
const char *host_cpu(HostTarget target);
const char *host_features(HostTarget target);
// Bind only target-specific FP intrinsics; execution policy lives in C stubs.
void bind_stub_fp_environment(llvm::Module &module);

// Target-dependent FP controls are bound only after loading the portable seed.
// Tokens are i64: MXCSR on x86, low FPCR/high FPSR on AArch64.
llvm::Value *save_fp_environment(llvm::IRBuilder<> &b);
void restore_fp_environment(llvm::IRBuilder<> &b, llvm::Value *saved);
} // namespace reemotion::aot::detail
