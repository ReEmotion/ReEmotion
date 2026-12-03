#include "pipeline.hpp"
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>
#include <optional>

namespace reemotion::aot::detail {
namespace {
class EeQuotaFastPathPass : public llvm::PassInfoMixin<EeQuotaFastPathPass> {
  std::optional<LoweringError> &error;

public:
  explicit EeQuotaFastPathPass(std::optional<LoweringError> &error)
      : error(error) {}

  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *fast = m.getFunction("reemotion_stub_consume_v1");
    auto *slow = m.getFunction("reemotion_stub_consume_boundary_v1");
    if (!fast && !slow)
      return llvm::PreservedAnalyses::all();
    auto fail = [&] {
      error = LoweringError{LoweringErrorKind::stub_module, 0,
                            "Invalid EE quota fast/boundary seed contract"};
      return llvm::PreservedAnalyses::all();
    };
    auto &c = m.getContext();
    auto *ptr = llvm::PointerType::getUnqual(c);
    auto *u32 = llvm::Type::getInt32Ty(c);
    auto *u64 = llvm::Type::getInt64Ty(c);
    if (!fast || !slow || fast->isDeclaration() || slow->isDeclaration() ||
        fast->getFunctionType() !=
            llvm::FunctionType::get(u32, {ptr, u64}, false) ||
        slow->getFunctionType() != llvm::FunctionType::get(u32, {ptr}, false) ||
        fast->getCallingConv() != llvm::CallingConv::C ||
        slow->getCallingConv() != llvm::CallingConv::C ||
        slow->hasFnAttribute(llvm::Attribute::AlwaysInline))
      return fail();
    // Only the seed's explicit boundary may become cold. Do not infer an
    // arbitrary CFG split, manufacture policy IR, or mark shared Runtime code.
    unsigned boundaries = 0, clocks = 0;
    for (auto &use : slow->uses()) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(use.getUser());
      if (!call || !call->isCallee(&use) || call->getFunction() != fast ||
          call->getCallingConv() != llvm::CallingConv::C ||
          call->arg_size() != 1)
        return fail();
      ++boundaries;
    }
    for (auto &i : llvm::instructions(*fast))
      if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
        if (auto *f = call->getCalledFunction();
            f && f->getName() == "reemotion_ee_clock_v2")
          return fail();
    for (auto &i : llvm::instructions(*slow))
      if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
        if (auto *f = call->getCalledFunction();
            f && f->getName() == "reemotion_ee_clock_v2")
          ++clocks;
    if (boundaries != 1 || clocks != 1)
      return fail();

    // EE/VU composition temporarily externalizes seed definitions. After
    // proving the sole owned caller, restore this C-private helper's linkage.
    slow->setLinkage(llvm::GlobalValue::InternalLinkage);
    slow->removeFnAttr(llvm::Attribute::InlineHint);
    slow->addFnAttr(llvm::Attribute::NoInline);
    slow->addFnAttr(llvm::Attribute::Cold);
    // Keep the fast function's ordinary inline policy. In particular this
    // does not add alwaysinline, alias promises or a new calling convention.
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
Result<void, LoweringError> run_ee_quota_fast_path_pass(llvm::Module &m) {
  std::optional<LoweringError> error;
  llvm::ModuleAnalysisManager analyses;
  EeQuotaFastPathPass(error).run(m, analyses);
  if (error)
    return failure(std::move(*error));
  std::string message;
  llvm::raw_string_ostream diagnostic(message);
  if (llvm::verifyModule(m, &diagnostic))
    return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                 std::move(message)});
  return {};
}
} // namespace reemotion::aot::detail
