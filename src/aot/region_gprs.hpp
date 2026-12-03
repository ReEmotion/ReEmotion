#pragma once
#include "reemotion/runtime/ee_context.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/Transforms/Utils/PromoteMemToReg.h>
#include <vector>

namespace reemotion::aot::detail {
// Private region ABI: two fixed i128 slots, with per-destination register maps.
inline void promote_region_gprs(const std::vector<llvm::Function *> &regions,
                                llvm::Function *initial) {
  struct Access {
    llvm::Instruction *instruction;
    unsigned reg, shift, bits;
  };
  struct Info {
    std::array<unsigned, 2> regs{};
    std::vector<Access> accesses;
  };
  llvm::DenseMap<llvm::Function *, Info> info;
  for (auto *f : regions) {
    auto &data = info[f];
    if (f == initial || f->hasFnAttribute("reemotion.loop.context.candidate"))
      continue; // The entry helper has not initialized CPU yet.
    std::array<unsigned, 32> score{};
    unsigned calls = 0;
    for (auto &i : llvm::instructions(f))
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
        auto *target = call->getCalledFunction();
        if (!call->isMustTailCall() ||
            std::find(regions.begin(), regions.end(), target) == regions.end())
          ++calls;
      }
    bool safe = true;
    for (auto &i : llvm::instructions(f)) {
      llvm::Value *pointer = nullptr;
      llvm::Type *type = nullptr;
      if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i)) {
        if (load->isVolatile() || load->isAtomic()) {
          safe = false;
          break;
        }
        pointer = load->getPointerOperand();
        type = load->getType();
      } else if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i)) {
        if (store->isVolatile() || store->isAtomic()) {
          safe = false;
          break;
        }
        pointer = store->getPointerOperand();
        type = store->getValueOperand()->getType();
      } else
        continue;
      int64_t offset = 0;
      auto *base = llvm::GetPointerBaseWithConstantOffset(pointer, offset,
                                                          f->getDataLayout());
      if (base != f->getArg(0)) {
        auto *object = llvm::getUnderlyingObject(pointer);
        auto *inst = llvm::dyn_cast<llvm::Instruction>(object);
        // Reject regions with unresolved memory aliases. Direct accesses to
        // the independently allocated Machine/frame/scratch cannot alias CPU.
        if (object != f->getArg(1) && object != f->getArg(2) &&
            !llvm::isa<llvm::AllocaInst>(object) &&
            !(inst && inst->getMetadata("reemotion.region.disjoint"))) {
          safe = false;
          break;
        }
        continue;
      }
      constexpr auto begin = offsetof(ReEmotionEeContextV1, gpr);
      constexpr auto end = begin + sizeof(ReEmotionEeContextV1::gpr);
      if (offset < 0) {
        safe = false;
        break;
      }
      auto bytes = f->getDataLayout().getTypeStoreSize(type);
      if (uint64_t(offset) >= end || uint64_t(offset) + bytes <= begin)
        continue;
      if (!type->isIntegerTy() || offset < int64_t(begin) ||
          uint64_t(offset) + bytes > end ||
          (uint64_t(offset) - begin) % 16 + bytes > 16) {
        safe = false;
        break;
      }
      unsigned reg = (offset - begin) / 16;
      if (!reg)
        continue;
      data.accesses.push_back({&i, reg, unsigned((offset - begin) % 16) * 8,
                               type->getIntegerBitWidth()});
      ++score[reg];
    }
    if (!safe) {
      data.accesses.clear();
      continue;
    }
    for (auto &slot : data.regs) {
      unsigned best = 0;
      for (unsigned n = 1; n < 32; ++n)
        if (score[n] > score[best])
          best = n;
      // Each opaque call requires a full materialization and reload per slot.
      // Do not add a cache when its static memory cost consumes all savings.
      if (!score[best] || score[best] <= std::uint64_t(calls) * 2)
        break;
      slot = best;
      score[best] = 0;
    }
  }
  for (auto *f : regions) {
    auto &data = info[f];
    llvm::IRBuilder<> b(&*f->getEntryBlock().getFirstInsertionPt());
    auto *i128 = b.getInt128Ty();
    std::array<llvm::AllocaInst *, 2> slots{};
    auto address = [&](llvm::IRBuilder<> &builder, unsigned reg) {
      return builder.CreateConstGEP1_64(builder.getInt8Ty(), f->getArg(0),
                                        offsetof(ReEmotionEeContextV1, gpr) +
                                            reg * 16);
    };
    for (unsigned n = 0; n < 2; ++n)
      if (data.regs[n]) {
        slots[n] = b.CreateAlloca(i128, nullptr, "gpr.cache");
        b.CreateStore(f->getArg(4 + n), slots[n]);
      }
    std::vector<llvm::Instruction *> barriers;
    for (auto &i : llvm::instructions(f))
      if (llvm::isa<llvm::CallInst>(i) || llvm::isa<llvm::ReturnInst>(i))
        barriers.push_back(&i);
    for (auto a : data.accesses)
      for (unsigned n = 0; n < 2; ++n)
        if (a.reg == data.regs[n]) {
          llvm::IRBuilder<> at(a.instruction);
          auto *value = at.CreateLoad(i128, slots[n]);
          if (auto *load = llvm::dyn_cast<llvm::LoadInst>(a.instruction)) {
            llvm::Value *v = value;
            if (a.shift)
              v = at.CreateLShr(v, a.shift);
            v = at.CreateTruncOrBitCast(v, load->getType());
            load->replaceAllUsesWith(v);
            load->eraseFromParent();
          } else {
            auto *store = llvm::cast<llvm::StoreInst>(a.instruction);
            auto mask = llvm::APInt::getBitsSet(128, a.shift, a.shift + a.bits);
            auto *v = at.CreateZExtOrBitCast(store->getValueOperand(), i128);
            if (a.shift)
              v = at.CreateShl(v, a.shift);
            at.CreateStore(
                at.CreateOr(
                    at.CreateAnd(value, llvm::ConstantInt::get(i128, ~mask)),
                    v),
                slots[n]);
            store->eraseFromParent();
          }
        }
    for (auto *i : barriers) {
      auto *call = llvm::dyn_cast<llvm::CallInst>(i);
      if (auto *ret = llvm::dyn_cast<llvm::ReturnInst>(i))
        if (auto *previous = llvm::dyn_cast_or_null<llvm::CallInst>(
                ret->getPrevNonDebugInstruction());
            previous && previous->isMustTailCall())
          continue;
      auto *target = call ? call->getCalledFunction() : nullptr;
      const bool transfer =
          call && call->isMustTailCall() && info.contains(target);
      llvm::IRBuilder<> at(i);
      for (unsigned n = 0; n < 2; ++n)
        if (slots[n]) {
          const auto &dest =
              transfer ? info[target].regs : std::array<unsigned, 2>{};
          if (std::find(dest.begin(), dest.end(), data.regs[n]) == dest.end())
            at.CreateStore(at.CreateLoad(i128, slots[n]),
                           address(at, data.regs[n]));
        }
      if (transfer) {
        for (unsigned n = 0; n < 2; ++n)
          if (auto reg = info[target].regs[n]) {
            llvm::Value *v = nullptr;
            for (unsigned s = 0; s < 2; ++s)
              if (data.regs[s] == reg)
                v = at.CreateLoad(i128, slots[s]);
            if (!v)
              v = at.CreateLoad(i128, address(at, reg));
            call->setArgOperand(4 + n, v);
          }
      } else if (call && !call->isMustTailCall()) {
        llvm::IRBuilder<> after(call->getNextNode());
        for (unsigned n = 0; n < 2; ++n)
          if (slots[n])
            after.CreateStore(
                after.CreateLoad(i128, address(after, data.regs[n])), slots[n]);
      }
    }
    llvm::SmallVector<llvm::AllocaInst *, 2> promote;
    for (auto *slot : slots)
      if (slot)
        promote.push_back(slot);
    if (!promote.empty()) {
      llvm::DominatorTree tree(*f);
      llvm::PromoteMemToReg(promote, tree);
    }
  }
}
} // namespace reemotion::aot::detail
