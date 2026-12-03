#include "pipeline.hpp"
#include "reemotion/ps2/ee_decode.hpp"
#include "reemotion/support/logger.hpp"
#include <array>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/SROA.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <map>

namespace reemotion::aot::detail {
namespace {
using O = ps2::EeOpcode;
bool scalar(O op) {
  switch (op) {
  case O::MULT:
  case O::MULTU:
  case O::MULT1:
  case O::MULTU1:
  case O::MADD:
  case O::MADDU:
  case O::MADD1:
  case O::MADDU1:
  case O::DIV:
  case O::DIVU:
  case O::DIV1:
  case O::DIVU1:
  case O::MFHI:
  case O::MFLO:
  case O::MTHI:
  case O::MTLO:
  case O::MFHI1:
  case O::MFLO1:
  case O::MTHI1:
  case O::MTLO1:
  case O::PLZCW:
    return true;
  default:
    return false;
  }
}
class EeIntegerPass : public llvm::PassInfoMixin<EeIntegerPass> {
public:
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *dispatch = m.getFunction("reemotion_stub_integer_v1");
    if (!dispatch)
      return llvm::PreservedAnalyses::all();
    llvm::SmallVector<llvm::CallInst *, 32> work;
    for (auto *user : dispatch->users())
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(user);
          call &&
          call->getFunction()->getName().starts_with("reemotion_lowered_m") &&
          call->arg_size() == 6)
        if (auto *op =
                llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(1));
            op && scalar(static_cast<O>(op->getZExtValue())))
          work.push_back(call);
    if (work.empty())
      return llvm::PreservedAnalyses::all();
    llvm::LoopAnalysisManager loops;
    llvm::FunctionAnalysisManager functions;
    llvm::CGSCCAnalysisManager calls;
    llvm::ModuleAnalysisManager modules;
    llvm::PassBuilder pb;
    pb.registerLoopAnalyses(loops);
    pb.registerFunctionAnalyses(functions);
    pb.registerCGSCCAnalyses(calls);
    pb.registerModuleAnalyses(modules);
    pb.crossRegisterProxies(loops, functions, calls, modules);
    llvm::FunctionPassManager simplify;
    simplify.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
    simplify.addPass(llvm::InstCombinePass());
    simplify.addPass(llvm::SimplifyCFGPass());
    auto reduce = [&](llvm::Function &f) {
      // Manual cloning/inlining mutates CFGs outside the pass manager.
      functions.invalidate(f, llvm::PreservedAnalyses::none());
      simplify.run(f, functions);
    };
    // Normalize the existing C semantics once. No new arithmetic, alias
    // promise, Runtime import, or guest cost policy is introduced by
    // specialization.
    for (auto name : {"reemotion_integer_effect", "reemotion_mmi_effect"})
      if (auto *f = m.getFunction(name); f && !f->isDeclaration())
        reduce(*f);
    using Key = std::array<std::uint64_t, 5>;
    std::map<Key, llvm::Function *> cache;
    unsigned expanded = 0;
    for (auto *call : work) {
      Key key{};
      bool constants = true;
      for (unsigned n = 0; n < key.size(); ++n) {
        auto *v = llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(n + 1));
        if (!v) {
          constants = false;
          break;
        }
        key[n] = v->getZExtValue();
      }
      if (!constants)
        continue;
      auto it = cache.find(key);
      llvm::Function *copy{};
      if (it != cache.end())
        copy = it->second;
      else {
        auto *source = m.getFunction(ps2::ee_mmi_info(static_cast<O>(key[0]))
                                         ? "reemotion_mmi_effect"
                                         : "reemotion_integer_effect");
        if (!source || source->isDeclaration())
          continue;
        copy = llvm::Function::Create(source->getFunctionType(),
                                      llvm::GlobalValue::InternalLinkage,
                                      "reemotion_integer_specialized", m);
        copy->copyAttributesFrom(source);
        copy->removeFnAttr(llvm::Attribute::NoInline);
        copy->removeFnAttr(llvm::Attribute::OptimizeNone);
        llvm::ValueToValueMapTy map;
        for (unsigned n = 0; n < source->arg_size(); ++n)
          map[source->getArg(n)] = n ? call->getArgOperand(n) : copy->getArg(0);
        llvm::SmallVector<llvm::ReturnInst *, 8> returns;
        llvm::CloneAndPruneFunctionInto(copy, source, map, false, returns);
        reduce(*copy);
        // Only these private C arithmetic routines may be expanded. In
        // particular this cannot inline Runtime/device calls or numeric loops.
        for (unsigned round = 0; round < 8; ++round) {
          llvm::SmallVector<llvm::CallInst *, 8> helpers;
          for (auto &i : llvm::instructions(copy))
            if (auto *c = llvm::dyn_cast<llvm::CallInst>(&i))
              if (auto *f = c->getCalledFunction();
                  f && !f->isDeclaration() &&
                  (f->getName().starts_with("reemotion_scalar_") ||
                   f->getName().starts_with("reemotion_word_") ||
                   f->getName() == "reemotion_signed_product" ||
                   f->getName() == "reemotion_leading_sign" ||
                   f->getName().starts_with("mmi_")))
                helpers.push_back(c);
          if (helpers.empty())
            break;
          for (auto *c : helpers) {
            llvm::InlineFunctionInfo info;
            llvm::InlineFunction(*c, info);
          }
          reduce(*copy);
        }
        cache.emplace(key, copy);
      }
      // Carry each original instruction's indivisible atom through expansion,
      // so region partitioning cannot split its committed/failure prefixes.
      for (auto &i : llvm::instructions(copy))
        i.setMetadata("reemotion.atom", call->getMetadata("reemotion.atom"));
      call->setCalledFunction(copy);
      llvm::InlineFunctionInfo info;
      if (llvm::InlineFunction(*call, info).isSuccess())
        ++expanded;
    }
    for (auto &[key, f] : cache)
      if (f->use_empty()) {
        functions.clear(*f, f->getName());
        f->eraseFromParent();
      }
    support::log(support::LogLevel::debug, "aot",
                 "Integer specialization; candidates={} forms={} expanded={}",
                 work.size(), cache.size(), expanded);
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
Result<void, LoweringError>
run_ee_integer_specialization_pass(llvm::Module &m) {
  llvm::ModuleAnalysisManager analyses;
  EeIntegerPass().run(m, analyses);
  return {};
}
} // namespace reemotion::aot::detail
