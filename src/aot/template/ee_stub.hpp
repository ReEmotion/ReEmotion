#pragma once

#include "reemotion/aot/llvm_lowering.hpp"
#include <llvm/IR/Module.h>

namespace reemotion::aot::detail {

// Member indices in the C-compiled context. Byte offsets are checked on load.
enum EeField : unsigned {
  layout_id,
  struct_bytes,
  pc,
  control_flags,
  branch_pc,
  after_delay_pc,
  captured_target,
  context_id,
  lifecycle_generation,
  control_generation,
  service_sequence,
  gpr,
  lo0,
  hi0,
  lo1,
  hi1,
  sa,
  reserved0,
  published_cost,
  pending_operation,
  state_features,
  fpr,
  fpu_acc,
  fcsr,
  unit_state_generation,
  reserved1,
  field_count
};
struct EeStub {
  // Handles refer into module and its caller-owned LLVMContext. Keep that
  // context alive through lowering, optimization and printing operations.
  std::unique_ptr<llvm::Module> module;
  llvm::StructType *context_type;
  llvm::Function *entry;
  llvm::Function *read;
  llvm::Function *write;
  llvm::Function *clone;
  llvm::Function *sync;
  llvm::StructType *machine_type;
  llvm::Function *consume;
  llvm::Function *syscall;
  llvm::StructType *reply_type;
  llvm::Function *cop1[3];
  llvm::StructType *numeric_type;
};
std::span<const unsigned char> embedded_ee_stub();
// Parse a fresh module, bind its target, then validate every shared layout.
// Source bytes are borrowed only during parsing; malformed seeds return errors.
Result<EeStub, LoweringError>
load_ee_stub(std::span<const unsigned char> bytes, llvm::LLVMContext &context,
             const llvm::DataLayout &expected_layout,
             const llvm::Triple &target);

} // namespace reemotion::aot::detail
