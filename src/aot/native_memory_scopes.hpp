#pragma once
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
namespace reemotion::aot::detail {
// Separate from backing/control scopes below: this domain denotes only the
// invocation-local EE Context, independently allocated by its wrapper.
// Context-free memory providers and clock imports cannot observe that record;
// unlike CPU-observing handoffs, they need not force its fields to memory.
inline void annotate_private_context_calls(llvm::Module &m) {
  auto *inventory =
      m.getOrInsertNamedMetadata("reemotion.private.context.scope");
  llvm::MDNode *scopes;
  if (inventory->getNumOperands())
    scopes = inventory->getOperand(0);
  else {
    llvm::MDBuilder b(m.getContext());
    auto *domain = b.createAnonymousAliasScopeDomain("private EE Context");
    scopes =
        llvm::MDNode::get(m.getContext(), b.createAnonymousAliasScope(domain));
    inventory->addOperand(scopes);
  }
  auto append = [&](llvm::Instruction &i, unsigned kind) {
    auto *old = i.getMetadata(kind);
    if (old)
      for (auto &operand : old->operands())
        if (operand.get() == scopes->getOperand(0).get())
          return;
    i.setMetadata(kind, llvm::MDNode::concatenate(old, scopes));
  };
  for (auto &f : m) {
    llvm::Value *cpu = nullptr;
    if (f.getName().starts_with("reemotion_lowered_m")) {
      if (f.getName().contains("_region_") && f.arg_size() >= 6)
        cpu = f.getArg(0);
      if (!cpu || f.hasFnAttribute("reemotion.local.context"))
        for (auto &i : llvm::instructions(f))
          if (auto *a = llvm::dyn_cast<llvm::AllocaInst>(&i);
              a && a->getAllocatedType()->isStructTy() &&
              a->getAllocatedType()->getStructName() ==
                  "struct.ReEmotionEeContextV1")
            cpu = a;
    }
    for (auto &i : llvm::instructions(f)) {
      llvm::Value *pointer = nullptr;
      if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i))
        pointer = load->getPointerOperand();
      else if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
        pointer = store->getPointerOperand();
      if (cpu && pointer && llvm::getUnderlyingObject(pointer) == cpu)
        append(i, llvm::LLVMContext::MD_alias_scope);
      auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
      auto *callee = call ? call->getCalledFunction() : nullptr;
      if (!callee)
        continue;
      auto name = callee->getName();
      if (call->getMetadata("reemotion.memory") ||
          name == "reemotion_ee_clock_v2" ||
          name == "reemotion_ee_intc_wait_v1" ||
          name == "reemotion_ee_poll_wait_v1" ||
          name == "reemotion_stub_consume_v1" ||
          name == "reemotion_stub_fetch_v1" ||
          name == "reemotion_stub_code_check_v1" ||
          name.starts_with("reemotion_stub_code_pages"))
        append(i, llvm::LLVMContext::MD_noalias);
    }
  }
}
// Native entry checks that host Context and control objects lie outside every
// guest backing, and that Context objects do not overlap controls. Backings
// stay fixed through an invocation; CPU-observing callbacks revalidate
// admission. Scope metadata describes accesses, without readonly/noalias
// pointer promises or any claim that a callback cannot modify the Context it
// receives.
inline void annotate_native_memory_scopes(llvm::Module &m) {
  llvm::MDBuilder md(m.getContext());
  auto *domain = md.createAnonymousAliasScopeDomain(
      "native host Context vs guest backing");
  auto *cpu = md.createAnonymousAliasScope(domain, "host Context");
  auto *guest = md.createAnonymousAliasScope(domain, "guest backing");
  auto *control = md.createAnonymousAliasScope(domain, "host control");
  auto *cpu_list = llvm::MDNode::get(m.getContext(), cpu);
  auto *guest_list = llvm::MDNode::get(m.getContext(), guest);
  auto *control_list = llvm::MDNode::get(m.getContext(), control);
  auto *other_list = llvm::MDNode::get(m.getContext(), {guest, control});
  auto *guest_others = llvm::MDNode::get(m.getContext(), {cpu, control});
  auto *control_others = llvm::MDNode::get(m.getContext(), {cpu, guest});
  for (auto &f : m)
    for (auto &bb : f)
      for (auto &instruction : bb) {
        llvm::Value *pointer = nullptr;
        if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&instruction)) {
          if (load->isVolatile() || load->isAtomic())
            continue;
          pointer = load->getPointerOperand();
        } else if (auto *store =
                       llvm::dyn_cast<llvm::StoreInst>(&instruction)) {
          if (store->isVolatile() || store->isAtomic())
            continue;
          pointer = store->getPointerOperand();
        } else
          continue;
        unsigned kind = instruction.getMetadata("reemotion.guest.backing")  ? 2
                        : instruction.getMetadata("reemotion.host.context") ? 1
                        : instruction.getMetadata("reemotion.host.control") ? 3
                                                                            : 0;
        if (!kind)
          for (auto *value = pointer->stripPointerCasts();;) {
            auto *gep = llvm::dyn_cast<llvm::GEPOperator>(value);
            if (!gep)
              break;
            if (auto *type = llvm::dyn_cast<llvm::StructType>(
                    gep->getSourceElementType());
                type && type->hasName() &&
                type->getName().starts_with("struct.ReEmotionEeContextV1")) {
              kind = 1;
              break;
            }
            if (auto *type = llvm::dyn_cast<llvm::StructType>(
                    gep->getSourceElementType());
                type && type->hasName() &&
                (type->getName().starts_with("struct.ReEmotionMachineV1") ||
                 type->getName().starts_with("struct.ReEmotionMemoryViewV1") ||
                 type->getName().starts_with("struct.ReEmotionCop0StateV1"))) {
              kind = 3;
              break;
            }
            value = gep->getPointerOperand()->stripPointerCasts();
          }
        if (!kind)
          continue;
        instruction.setMetadata(kind == 1   ? "reemotion.host.context"
                                : kind == 2 ? "reemotion.guest.backing"
                                            : "reemotion.host.control",
                                llvm::MDNode::get(m.getContext(), {}));
        auto append = [&](unsigned id, llvm::MDNode *list) {
          instruction.setMetadata(
              id, llvm::MDNode::concatenate(instruction.getMetadata(id), list));
        };
        append(llvm::LLVMContext::MD_alias_scope, kind == 1   ? cpu_list
                                                  : kind == 2 ? guest_list
                                                              : control_list);
        append(llvm::LLVMContext::MD_noalias, kind == 1   ? other_list
                                              : kind == 2 ? guest_others
                                                          : control_others);
      }
}
} // namespace reemotion::aot::detail
