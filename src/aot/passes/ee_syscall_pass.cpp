#include "pipeline.hpp"
#include <algorithm>
#include <array>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/MapVector.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/KnownBits.h>
#include <llvm/Support/raw_ostream.h>
#include <optional>

namespace reemotion::aot::detail {
namespace {
using llvm::KnownBits;
struct Service {
  unsigned selector;
  const char *helper;
};
constexpr Service services[]{
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  {selector, "reemotion_stub_hle_" #name "_v1"},
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
};
const Service *service(unsigned selector) {
  for (const auto &s : services)
    if (s.selector == selector)
      return &s;
  return nullptr;
}
KnownBits known(llvm::APInt zero, llvm::APInt one) {
  KnownBits result(zero.getBitWidth());
  result.Zero = std::move(zero);
  result.One = std::move(one);
  return result;
}
KnownBits meet(const KnownBits &a, const KnownBits &b) {
  return known(a.Zero & b.Zero, a.One & b.One);
}
struct Banks {
  std::array<KnownBits, 32> registers;
  bool reachable = false;
  Banks() {
    for (auto &r : registers)
      r = KnownBits(128);
  }
  bool operator==(const Banks &other) const {
    return reachable == other.reachable && registers == other.registers;
  }
};
// Analyze real LLVM predecessors, including startup switches and indirect
// return tables. No source traversal or block-name convention proves a call.
class SelectorAnalysis {
  llvm::Function &function;
  llvm::Value *local;
  const llvm::DataLayout &layout;
  llvm::DenseMap<const llvm::Value *, KnownBits> values;
  // Banks is large: hash only its index, not a copy in every empty bucket.
  // Allocate all slots once; the fixed-point sweep still follows LLVM order.
  llvm::DenseMap<const llvm::BasicBlock *, std::size_t> output_indices;
  std::vector<Banks> outputs;
  const Banks &output(const llvm::BasicBlock *block) const {
    return outputs[output_indices.find(block)->second];
  }
  bool changed = false;
  unsigned budget = 1000000;
  struct Field {
    unsigned reg, bit;
  };
  std::optional<Field> field(llvm::Value *pointer, unsigned width) const {
    int64_t offset = 0;
    auto *base =
        llvm::GetPointerBaseWithConstantOffset(pointer, offset, layout);
    if (base != local || offset < 64 || offset >= 576 || width > 128 ||
        (offset - 64) % 16 * 8 + width > 128)
      return {};
    return Field{unsigned((offset - 64) / 16),
                 unsigned((offset - 64) % 16 * 8)};
  }
  KnownBits bits(const llvm::Value *value) const {
    const unsigned width = value->getType()->getIntegerBitWidth();
    if (const auto *c = llvm::dyn_cast<llvm::ConstantInt>(value))
      return known(~c->getValue(), c->getValue());
    auto it = values.find(value);
    return it == values.end() ? KnownBits(width) : it->second;
  }
  void assign(const llvm::Value *value, const KnownBits &known) {
    auto it = values.find(value);
    if (it == values.end() || !(it->second == known)) {
      values.insert_or_assign(value, known);
      changed = true;
    }
  }
  KnownBits evaluate(llvm::Instruction &i, const Banks &state) const {
    const auto width = i.getType()->getIntegerBitWidth();
    if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i)) {
      if (auto f = field(load->getPointerOperand(), width)) {
        const auto &r = state.registers[f->reg];
        return known(r.Zero.lshr(f->bit).trunc(width),
                     r.One.lshr(f->bit).trunc(width));
      }
    }
    if (auto *phi = llvm::dyn_cast<llvm::PHINode>(&i)) {
      std::optional<KnownBits> merged;
      for (unsigned n = 0; n < phi->getNumIncomingValues(); ++n) {
        if (!output(phi->getIncomingBlock(n)).reachable)
          continue;
        const auto v = bits(phi->getIncomingValue(n));
        merged = merged ? meet(*merged, v) : v;
      }
      return merged.value_or(KnownBits(width));
    }
    if (llvm::isa<llvm::SelectInst>(i)) {
      const auto condition = bits(i.getOperand(0));
      if (condition.isConstant())
        return bits(i.getOperand(condition.getConstant().isZero() ? 2 : 1));
      return meet(bits(i.getOperand(1)), bits(i.getOperand(2)));
    }
    if (i.getNumOperands() && i.getOperand(0)->getType()->isIntegerTy()) {
      const auto a = bits(i.getOperand(0));
      switch (i.getOpcode()) {
      case llvm::Instruction::Trunc:
        return a.trunc(width);
      case llvm::Instruction::ZExt:
        return a.zext(width);
      case llvm::Instruction::SExt:
        return a.sext(width);
      default:
        break;
      }
      if (llvm::isa<llvm::BinaryOperator>(i)) {
        const auto b = bits(i.getOperand(1));
        switch (i.getOpcode()) {
        case llvm::Instruction::And:
          return a & b;
        case llvm::Instruction::Or:
          return a | b;
        case llvm::Instruction::Xor:
          return a ^ b;
        case llvm::Instruction::Add:
          return KnownBits::computeForAddSub(true, false, false, a, b);
        case llvm::Instruction::Sub:
          return KnownBits::computeForAddSub(false, false, false, a, b);
        case llvm::Instruction::Shl:
          return KnownBits::shl(a, b);
        case llvm::Instruction::LShr:
          return KnownBits::lshr(a, b);
        case llvm::Instruction::AShr:
          return KnownBits::ashr(a, b);
        default:
          break;
        }
      }
    }
    return KnownBits(width);
  }
  static void invalidate(Banks &state, uint32_t mask) {
    for (unsigned r = 0; r < 32; ++r)
      if (mask & (1u << r))
        state.registers[r] = KnownBits(128);
  }
  void transfer(llvm::Instruction &i, Banks &state) {
    if (i.getType()->isIntegerTy() && i.getType()->getIntegerBitWidth() <= 128)
      assign(&i, evaluate(i, state));
    if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i)) {
      auto *v = store->getValueOperand();
      if (v->getType()->isIntegerTy()) {
        const auto width = v->getType()->getIntegerBitWidth();
        if (auto f = field(store->getPointerOperand(), width)) {
          auto &r = state.registers[f->reg];
          const auto incoming = bits(v).anyextOrTrunc(128);
          const auto mask =
              llvm::APInt::getBitsSet(128, f->bit, f->bit + width);
          r = known((r.Zero & ~mask) | (incoming.Zero.shl(f->bit) & mask),
                    (r.One & ~mask) | (incoming.One.shl(f->bit) & mask));
          return;
        }
      }
      int64_t offset = 0;
      auto *base = llvm::GetPointerBaseWithConstantOffset(
          store->getPointerOperand(), offset, layout);
      // Known other allocas/globals are disjoint. Any unidentified write can
      // alias the local record, even when it lacks a convenient typed GEP.
      if (base != local && (llvm::isa<llvm::AllocaInst>(base) ||
                            llvm::isa<llvm::GlobalVariable>(base)))
        return;
      const auto bytes = layout.getTypeStoreSize(v->getType());
      if (base == local && !bytes.isScalable() &&
          (offset >= 576 ||
           (offset >= 0 && offset + bytes.getFixedValue() <= 64)))
        return;
      invalidate(state, UINT32_MAX);
    } else if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i)) {
      auto *effect = call->getMetadata("reemotion.gpr.effects");
      auto *mask = effect && effect->getNumOperands() == 1
                       ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(
                             effect->getOperand(0))
                       : nullptr;
      invalidate(state, mask && mask->getBitWidth() <= 32
                            ? unsigned(mask->getZExtValue())
                            : UINT32_MAX);
    }
  }

public:
  SelectorAnalysis(llvm::Function &f, llvm::Value *l)
      : function(f), local(l), layout(f.getParent()->getDataLayout()) {
    output_indices.reserve(f.size());
    outputs.resize(f.size());
    std::size_t index = 0, instructions = 0;
    for (const auto &block : f) {
      output_indices.try_emplace(&block, index++);
      instructions += block.size();
    }
    values.reserve(instructions);
  }
  bool run() {
    do {
      changed = false;
      for (auto &block : function) {
        Banks state;
        if (&block == &function.getEntryBlock())
          state.reachable = true;
        else {
          for (auto *pred : llvm::predecessors(&block)) {
            const auto &previous = output(pred);
            if (!previous.reachable)
              continue;
            if (!state.reachable)
              state = previous;
            else
              for (unsigned r = 0; r < 32; ++r)
                state.registers[r] =
                    meet(state.registers[r], previous.registers[r]);
          }
        }
        if (!state.reachable)
          continue;
        for (auto &i : block) {
          if (!budget--)
            return false; // Loss of proof retains the generic call.
          transfer(i, state);
        }
        auto &previous = outputs[output_indices.find(&block)->second];
        if (!(previous == state)) {
          previous = state;
          changed = true;
        }
      }
    } while (changed);
    return true;
  }
  std::optional<unsigned> selector(const llvm::CallInst &call) const {
    auto it = values.find(call.getArgOperand(4));
    const auto known = llvm::isa<llvm::ConstantInt>(call.getArgOperand(4))
                           ? bits(call.getArgOperand(4))
                       : it == values.end() ? KnownBits(32)
                                            : it->second;
    if (!known.isConstant())
      return {};
    return unsigned(known.getConstant().getZExtValue());
  }
};
class EeSyscallSpecializationPass
    : public llvm::PassInfoMixin<EeSyscallSpecializationPass> {
  std::optional<LoweringError> &error;

public:
  explicit EeSyscallSpecializationPass(std::optional<LoweringError> &e)
      : error(e) {}
  llvm::PreservedAnalyses run(llvm::Module &m, llvm::ModuleAnalysisManager &) {
    auto *marker = m.getFunction("reemotion_marker_syscall_v1");
    if (!marker)
      return llvm::PreservedAnalyses::all();
    auto fail = [&](const char *message) {
      error = LoweringError{LoweringErrorKind::invalid_ir, 0, message};
    };
    llvm::SmallVector<llvm::CallInst *, 16> calls;
    calls.reserve(marker->getNumUses());
    for (auto *user : marker->users()) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(user);
      if (!call || call->arg_size() != 6 || !call->getType()->isIntegerTy(32) ||
          !call->getArgOperand(3)->getType()->isIntegerTy(32) ||
          !call->getArgOperand(4)->getType()->isIntegerTy(32) ||
          !call->getMetadata("reemotion.syscall")) {
        fail("Malformed syscall marker or missing provenance");
        return llvm::PreservedAnalyses::all();
      }
      calls.push_back(call);
    }
    // Rewrite proved sites, then repeat: a direct call's declared v0 effect
    // can preserve facts that the original generic handoff had to invalidate.
    bool progress;
    do {
      progress = false;
      llvm::MapVector<llvm::Function *, llvm::SmallVector<llvm::CallInst *, 16>>
          grouped;
      grouped.reserve(calls.size());
      for (auto *call : calls)
        grouped[call->getFunction()].push_back(call);
      llvm::SmallVector<llvm::CallInst *, 16> replaced;
      for (const auto &[function, sites] : grouped) {
        SelectorAnalysis analysis(*function, sites.front()->getArgOperand(1));
        if (!analysis.run())
          continue;
        for (auto *call : sites) {
          auto *code =
              llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(3));
          auto selector = analysis.selector(*call);
          const auto *s = selector ? service(*selector) : nullptr;
          if (!code || !code->isZero() || !s)
            continue;
          auto *helper = m.getFunction(s->helper);
          if (!helper || helper->isDeclaration()) {
            fail("Missing direct HLE C helper");
            return llvm::PreservedAnalyses::none();
          }
          llvm::IRBuilder<> b(call);
          auto *direct = b.CreateCall(
              helper, {call->getArgOperand(0), call->getArgOperand(1),
                       call->getArgOperand(2), call->getArgOperand(5)});
          direct->setMetadata("reemotion.syscall",
                              call->getMetadata("reemotion.syscall"));
          direct->setMetadata(
              "reemotion.gpr.effects",
              llvm::MDNode::get(m.getContext(), {llvm::ConstantAsMetadata::get(
                                                    b.getInt32(5))}));
          call->replaceAllUsesWith(direct);
          replaced.push_back(call);
          progress = true;
        }
      }
      for (auto *call : replaced) {
        calls.erase(std::find(calls.begin(), calls.end(), call));
        call->eraseFromParent();
      }
    } while (progress && !calls.empty());
    auto *generic = m.getFunction("reemotion_stub_syscall_handoff_v1");
    for (auto *call : calls) {
      llvm::IRBuilder<> b(call);
      auto *fallback =
          b.CreateCall(generic, {call->getArgOperand(0), call->getArgOperand(1),
                                 call->getArgOperand(2), call->getArgOperand(3),
                                 call->getArgOperand(5)});
      fallback->setMetadata("reemotion.syscall",
                            call->getMetadata("reemotion.syscall"));
      call->replaceAllUsesWith(fallback);
      call->eraseFromParent();
    }
    marker->eraseFromParent();
    return llvm::PreservedAnalyses::none();
  }
};
} // namespace
Result<void, LoweringError>
run_ee_syscall_specialization_pass(llvm::Module &m) {
  std::optional<LoweringError> error;
  llvm::ModuleAnalysisManager analyses;
  llvm::PassBuilder builder;
  builder.registerModuleAnalyses(analyses);
  llvm::ModulePassManager pipeline;
  pipeline.addPass(EeSyscallSpecializationPass(error));
  pipeline.run(m, analyses);
  if (error)
    return failure(std::move(*error));
  std::string message;
  llvm::raw_string_ostream out(message);
  if (llvm::verifyModule(m, &out))
    return failure(
        LoweringError{LoweringErrorKind::llvm_verification, 0, message});
  return {};
}
} // namespace reemotion::aot::detail
