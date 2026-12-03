#include "pipeline.hpp"
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SCCIterator.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>

namespace reemotion::aot::detail {
namespace {
bool guard(const llvm::Function &f) {
  auto n = f.getName();
  return n == "reemotion_stub_consume_boundary_v1" ||
         n == "reemotion_stub_code_check_v1" ||
         n == "reemotion_stub_code_pages_clean_v1" ||
         n.starts_with("reemotion_stub_code_pages_v1_");
}
bool leaf(const llvm::Function &f) {
  // Preserve the bounded address-proof chain too. Leaving its ordinary C call
  // inside a preserving guard forces the guard to save unrelated live vectors.
  auto n = f.getName();
  return n == "reemotion_map_address" || n == "reemotion_view_address" ||
         n == "reemotion_stub_fetch_v1";
}
bool eligible(const llvm::Function &f) {
  return !f.isDeclaration() && !f.isVarArg() &&
         (f.getCallingConv() == llvm::CallingConv::C ||
          f.getCallingConv() == llvm::CallingConv::Fast) &&
         !f.hasFnAttribute(llvm::Attribute::Naked) &&
         f.getInstructionCount() <= 1024;
}
} // namespace
Result<void, LoweringError> run_ee_vector_call_pass(llvm::Module &m) {
  // Backend conventions are target-specific. Unknown targets retain C helpers.
  const auto arch = m.getTargetTriple().getArch();
  if (arch != llvm::Triple::x86_64 && arch != llvm::Triple::aarch64)
    return {};
  llvm::DenseMap<llvm::Function *, llvm::Function *> copies;
  unsigned copied_instructions = 0;
  // Retain the same module-wide budget and reuse existing copies even when
  // a later pass invocation encounters owners previously rejected by the cap.
  for (auto &f : m)
    if (f.hasLocalLinkage() && !f.isDeclaration() &&
        f.getCallingConv() == llvm::CallingConv::PreserveAll &&
        f.getName().ends_with(".vector_guard")) {
      auto name =
          f.getName().drop_back(llvm::StringRef(".vector_guard").size());
      if (auto *original = m.getFunction(name);
          original && (guard(*original) || leaf(*original)) &&
          original->getFunctionType() == f.getFunctionType()) {
        copies[original] = &f;
        copied_instructions += f.getInstructionCount();
      }
    }
  llvm::SmallVector<llvm::Function *, 16> owners;
  for (auto &f : m)
    if (!f.isDeclaration() && f.getName().starts_with("reemotion_lowered_m"))
      owners.push_back(&f);
  for (auto *owner : owners) {
    llvm::SmallVector<llvm::CallInst *, 8> sites;
    bool selected = false, safe = true;
    for (auto it = llvm::scc_begin(owner); !it.isAtEnd(); ++it) {
      if (!it.hasCycle())
        continue;
      llvm::DenseSet<llvm::BasicBlock *> cycle(it->begin(), it->end());
      bool active = false;
      for (auto *bb : *it)
        for (auto &phi : bb->phis())
          if (auto *type = llvm::dyn_cast<llvm::FixedVectorType>(phi.getType());
              type && type->getPrimitiveSizeInBits() <= 128)
            for (auto *user : phi.users())
              if (auto *i = llvm::dyn_cast<llvm::Instruction>(user))
                active |= cycle.contains(i->getParent()) &&
                          !llvm::isa<llvm::PHINode>(i);
      for (auto *bb : *it)
        for (auto &i : *bb)
          if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i)) {
            auto *f = call->getCalledFunction();
            if (f && f->isIntrinsic())
              continue;
            if (!f || !guard(*f) || !eligible(*f) ||
                !llvm::isa<llvm::CallInst>(call) || call->isMustTailCall() ||
                call->getCallingConv() != f->getCallingConv()) {
              safe = false;
              continue;
            }
            if (active)
              sites.push_back(llvm::cast<llvm::CallInst>(call));
          }
      selected |= active;
    }
    if (!selected || !safe || sites.empty())
      continue;
    // Plan the whole owner before mutation. Bounds include transitive copies;
    // budget rejection leaves every call for this owner unchanged.
    llvm::SmallVector<llvm::Function *, 8> plan;
    llvm::DenseSet<llvm::Function *> seen;
    for (auto *site : sites)
      if (seen.insert(site->getCalledFunction()).second)
        plan.push_back(site->getCalledFunction());
    unsigned instructions = 0;
    for (unsigned n = 0; n < plan.size() && safe; ++n) {
      auto *f = plan[n];
      if (!eligible(*f)) {
        safe = false;
        break;
      }
      if (!copies.contains(f))
        instructions += f->getInstructionCount();
      for (auto &i : llvm::instructions(f))
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
          if (auto *target = call->getCalledFunction();
              target && leaf(*target)) {
            if (!llvm::isa<llvm::CallInst>(call) || call->isMustTailCall() ||
                call->getCallingConv() != target->getCallingConv()) {
              safe = false;
              break;
            }
            if (seen.insert(target).second)
              plan.push_back(target);
          }
      if (plan.size() > 8 || copied_instructions + instructions > 4096)
        safe = false;
    }
    if (!safe)
      continue;
    for (auto *f : plan)
      if (!copies.contains(f)) {
        llvm::ValueToValueMapTy values;
        auto *copy = llvm::CloneFunction(f, values);
        copy->setName(f->getName() + ".vector_guard");
        copy->setLinkage(llvm::GlobalValue::InternalLinkage);
        copy->setVisibility(llvm::GlobalValue::DefaultVisibility);
        copy->setComdat(nullptr);
        copy->setCallingConv(llvm::CallingConv::PreserveAll);
        copies[f] = copy;
      }
    copied_instructions += instructions;
    for (auto *f : plan)
      for (auto &i : llvm::instructions(copies[f]))
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (auto *copy = copies.lookup(call->getCalledFunction())) {
            call->setCalledFunction(copy);
            call->setCallingConv(llvm::CallingConv::PreserveAll);
          }
    for (auto *site : sites) {
      site->setCalledFunction(copies.lookup(site->getCalledFunction()));
      site->setCallingConv(llvm::CallingConv::PreserveAll);
    }
  }
  std::string error;
  llvm::raw_string_ostream out(error);
  if (llvm::verifyModule(m, &out))
    return failure(
        LoweringError{LoweringErrorKind::llvm_verification, 0, error});
  return {};
}
} // namespace reemotion::aot::detail
