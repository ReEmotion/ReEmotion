#include "pipeline.hpp"
#include "reemotion/ps2/iop_cycles.h"
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/PassManager.h>
#include <optional>

namespace reemotion::aot::detail {
namespace {
class IopQuotaPass : public llvm::PassInfoMixin<IopQuotaPass> {
  std::optional<LoweringError> &diagnostic_;

public:
  explicit IopQuotaPass(std::optional<LoweringError> &error)
      : diagnostic_(error) {}
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *marker = m.getFunction("reemotion_marker_iop_quota_v1");
    if (!marker)
      return llvm::PreservedAnalyses::all();
    auto fail = [&](const char *message, unsigned pc = 0) {
      diagnostic_ = LoweringError{LoweringErrorKind::invalid_ir, pc, message};
      return llvm::PreservedAnalyses::all();
    };
    auto *body = m.getFunction("reemotion_iop_compiled_v1");
    auto *u32 = llvm::Type::getInt32Ty(m.getContext());
    auto *ptr = llvm::PointerType::getUnqual(m.getContext());
    if (!body || body->isDeclaration() ||
        body->getFunctionType() !=
            llvm::FunctionType::get(u32, {ptr, ptr, u32, u32}, false) ||
        !marker->isDeclaration() ||
        marker->getFunctionType() !=
            llvm::FunctionType::get(u32, {ptr, ptr, u32}, false))
      return fail("IOP quota Pass requires canonical marker and compiled body");
    struct Site {
      llvm::CallInst *call;
      std::uint32_t cost;
    };
    llvm::SmallVector<Site, 32> sites;
    for (auto *user : marker->users()) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(user);
      if (!call || call->arg_size() != 3 ||
          !call->getFunction()->getName().starts_with("reemotion_iop_m"))
        return fail("Invalid IOP quota marker use");
      auto *facts = call->getMetadata("reemotion.iop.quota");
      if (!facts || facts->getNumOperands() != 3)
        return fail("IOP quota marker lacks original instruction facts");
      std::uint32_t value[3]{};
      for (unsigned n = 0; n < 3; ++n) {
        auto *number =
            llvm::mdconst::dyn_extract<llvm::ConstantInt>(facts->getOperand(n));
        if (!number || number->getBitWidth() > 32)
          return fail("Malformed IOP quota instruction facts");
        value[n] = number->getZExtValue();
      }
      if (value[0] != 1 || (value[1] & 3))
        return fail("Unsupported IOP quota policy or unaligned instruction",
                    value[1]);
      sites.push_back({call, reemotion_iop_instruction_cycles_v1(value[2])});
    }
    // Validate every site before mutating. Cycles are compiler constants, not
    // run-time decoding or an optimizer inlining assumption. The body applies
    // this credit only to the successfully committed instruction.
    for (const auto &site : sites) {
      auto *call = site.call;
      llvm::IRBuilder<> b(call);
      auto *lowered =
          b.CreateCall(body, {call->getArgOperand(0), call->getArgOperand(1),
                              call->getArgOperand(2), b.getInt32(site.cost)});
      lowered->copyMetadata(*call);
      call->replaceAllUsesWith(lowered);
      call->eraseFromParent();
    }
    marker->eraseFromParent();
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
Result<void, LoweringError> run_iop_quota_pass(llvm::Module &m) {
  std::optional<LoweringError> error;
  llvm::ModuleAnalysisManager analyses;
  IopQuotaPass(error).run(m, analyses);
  if (error)
    return failure(std::move(*error));
  return {};
}
} // namespace reemotion::aot::detail
