#pragma once
#include "reemotion/aot/llvm_lowering.hpp"
#include <llvm/IR/Module.h>
namespace reemotion::aot::detail {
Result<void, LoweringError> run_ee_integer_specialization_pass(llvm::Module &);
Result<void, LoweringError> run_ee_syscall_specialization_pass(llvm::Module &);
Result<void, LoweringError> run_ee_thread_pass(llvm::Module &);
// Discover internal indirect candidates from owned startup bytes and PCs.
void run_ee_indirect_target_pass(llvm::Module &);
void run_ee_return_target_pass(llvm::Module &);
void run_ee_wait_loop_pass(llvm::Module &);
void run_ee_bitstream_pass(llvm::Module &);
// Prove individual accesses against their owned mapping stage before region
// partitioning. Unknown addresses retain their existing dynamic helper.
Result<void, LoweringError> run_ee_memory_specialization_pass(llvm::Module &);

Result<void, LoweringError>
run_ee_code_guard_pass(llvm::Module &, bool specialize_pages = false);
// Isolate the C seed boundary/provider path before ordinary O2/O3 inlining.
Result<void, LoweringError> run_ee_quota_fast_path_pass(llvm::Module &);
// Post-optimization, bounded private guard copies for live vector loops.
Result<void, LoweringError> run_ee_vector_call_pass(llvm::Module &);
// Mandatory semantic transforms are independent of the selected LLVM O level.
Result<void, LoweringError> run_ee_quota_pass(llvm::Module &);
Result<void, LoweringError> run_iop_quota_pass(llvm::Module &);
// Object-only, after final optimization. Consumes package facts, never PS2 IR.
Result<void, LoweringError> run_package_metadata_pass(llvm::Module &);
Result<void, LoweringError>
run_profiling_pass(llvm::Module &, bool accesses = false,
                   std::span<const std::uint32_t> points = {},
                   bool helpers = false);
} // namespace reemotion::aot::detail
