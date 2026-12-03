#include "host_target.hpp"
#include "reemotion/platform/fp_environment.h"
#include <llvm/IR/IntrinsicsAArch64.h>
#include <llvm/IR/IntrinsicsX86.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <mutex>

namespace reemotion::aot::detail {
const char *host_cpu(HostTarget target) {
  return target == HostTarget::aarch64 ? "cortex-a55" : "x86-64";
}
const char *host_features(HostTarget target) {
  return target == HostTarget::aarch64 ? "+neon" : "+avx2,-fma";
}
Result<std::unique_ptr<llvm::TargetMachine>, LoweringError>
create_host_target(HostTarget target, llvm::CodeGenOptLevel level) {
  if (target != HostTarget::x86_64 && target != HostTarget::aarch64)
    return failure(
        LoweringError{LoweringErrorKind::target, 0, "Unsupported host target"});
  static std::once_flag initialized;
  std::call_once(initialized, [] {
    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    LLVMInitializeAArch64AsmPrinter();
  });
  const llvm::Triple triple(target == HostTarget::aarch64
                                ? "aarch64-unknown-linux-gnu"
                                : "x86_64-unknown-linux-gnu");
  std::string error;
  const auto *backend = llvm::TargetRegistry::lookupTarget(triple.str(), error);
  if (!backend)
    return failure(LoweringError{LoweringErrorKind::target, 0, error});
  std::unique_ptr<llvm::TargetMachine> machine(backend->createTargetMachine(
      triple, host_cpu(target), host_features(target), llvm::TargetOptions{},
      llvm::Reloc::PIC_, std::nullopt, level));
  if (!machine)
    return failure(LoweringError{LoweringErrorKind::target, 0,
                                 "Cannot create host target machine"});
  return machine;
}
namespace {
bool arm(llvm::IRBuilder<> &b) {
  return b.GetInsertBlock()->getModule()->getTargetTriple().isAArch64();
}
llvm::Value *get(llvm::IRBuilder<> &b, llvm::Intrinsic::ID id) {
  return b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
      b.GetInsertBlock()->getModule(), id));
}
void set(llvm::IRBuilder<> &b, llvm::Intrinsic::ID id, llvm::Value *value) {
  b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                   b.GetInsertBlock()->getModule(), id),
               {value});
}
llvm::AllocaInst *mxcsr_slot(llvm::IRBuilder<> &b) {
  // Keep the intrinsic's temporary at entry even when binding inside a loop.
  llvm::IRBuilder<> entry(
      &b.GetInsertBlock()->getParent()->getEntryBlock(),
      b.GetInsertBlock()->getParent()->getEntryBlock().begin());
  return entry.CreateAlloca(b.getInt32Ty(), nullptr, "fp.controls");
}
} // namespace
llvm::Value *save_fp_environment(llvm::IRBuilder<> &b) {
  if (arm(b)) {
    auto *control = get(b, llvm::Intrinsic::aarch64_get_fpcr);
    auto *status = get(b, llvm::Intrinsic::aarch64_get_fpsr);
    return b.CreateOr(control, b.CreateShl(status, b.getInt64(32)), "saved.fp");
  }
  auto *slot = mxcsr_slot(b);
  set(b, llvm::Intrinsic::x86_sse_stmxcsr, slot);
  return b.CreateZExt(b.CreateLoad(b.getInt32Ty(), slot), b.getInt64Ty());
}
void restore_fp_environment(llvm::IRBuilder<> &b, llvm::Value *saved) {
  if (arm(b)) {
    set(b, llvm::Intrinsic::aarch64_set_fpcr,
        b.CreateAnd(saved, b.getInt64(UINT32_MAX)));
    set(b, llvm::Intrinsic::aarch64_set_fpsr,
        b.CreateLShr(saved, b.getInt64(32)));
  } else {
    auto *slot = mxcsr_slot(b);
    b.CreateStore(b.CreateTrunc(saved, b.getInt32Ty()), slot);
    set(b, llvm::Intrinsic::x86_sse_ldmxcsr, slot);
  }
}

void bind_stub_fp_environment(llvm::Module &module) {
  llvm::IRBuilder<> b(module.getContext());
  for (const char *name :
       {"reemotion_stub_fp_save_v1", "reemotion_stub_fp_restore_v1",
        "reemotion_stub_fp_arch_v1"}) {
    auto *function = module.getFunction(name);
    function->setLinkage(llvm::GlobalValue::InternalLinkage);
    function->addFnAttr(llvm::Attribute::InlineHint);
    function->addFnAttr(llvm::Attribute::StrictFP);
    b.SetInsertPoint(
        llvm::BasicBlock::Create(module.getContext(), "entry", function));
    if (function->getReturnType()->isIntegerTy(64))
      b.CreateRet(save_fp_environment(b));
    else if (function->getReturnType()->isIntegerTy(32))
      b.CreateRet(b.getInt32(module.getTargetTriple().isAArch64()));
    else {
      restore_fp_environment(b, function->getArg(0));
      b.CreateRetVoid();
    }
  }
}
} // namespace reemotion::aot::detail
