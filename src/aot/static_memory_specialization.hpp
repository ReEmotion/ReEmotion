#pragma once
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/static_mapping.hpp"
#include <algorithm>
#include <functional>
#include <llvm/ADT/DenseMap.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <span>
#include <string>
#include <vector>

namespace reemotion::aot::detail {
// Private compile-time specialization. No Runtime table/cache or new import.
inline std::pair<llvm::Function *, llvm::Function *>
specialize_static_memory(llvm::Module &m,
                         std::span<const ReEmotionMappingRangeV1> input,
                         const std::string &suffix) {
  auto *original = m.getFunction("reemotion_map_address");
  auto *read = m.getFunction("reemotion_stub_guest_read_static_v1");
  auto *write = m.getFunction("reemotion_stub_guest_write_static_v1");
  auto *raw_read = m.getFunction("reemotion_stub_read_static_v1");
  auto *raw_write = m.getFunction("reemotion_stub_write_static_v1");
  if (!original || !read || !write || !raw_read || !raw_write)
    return {read, write};
  std::vector<ReEmotionMappingRangeV1> ranges(input.begin(), input.end());
  std::sort(ranges.begin(), ranges.end(),
            [](const auto &a, const auto &b) { return a.address < b.address; });
  std::uint64_t end = 0;
  for (const auto &r : ranges) {
    // Do not change first-match precedence for overlapping inspection inputs.
    if (!r.length || r.address < end ||
        std::uint64_t(r.address) + r.length > (UINT64_C(1) << 32))
      return {read, write};
    end = std::uint64_t(r.address) + r.length;
  }
  auto &c = m.getContext();
  auto *map = llvm::Function::Create(original->getFunctionType(),
                                     llvm::GlobalValue::InternalLinkage,
                                     "reemotion_map_specialized_" + suffix, m);
  llvm::IRBuilder<> b(llvm::BasicBlock::Create(c, "entry", map));
  auto *invalid = llvm::BasicBlock::Create(c, "invalid", map);
  auto *address = b.CreateTrunc(map->getArg(2), b.getInt32Ty());
  auto *valid = b.CreateOr(
      b.CreateICmpEQ(map->getArg(2), b.CreateZExt(address, b.getInt64Ty())),
      b.CreateICmpEQ(map->getArg(2), b.CreateSExt(address, b.getInt64Ty())));
  auto *start = llvm::BasicBlock::Create(c, "lookup", map);
  b.CreateCondBr(valid, start, invalid);
  b.SetInsertPoint(invalid);
  b.CreateRet(b.getInt32(0));
  std::function<void(unsigned, unsigned, llvm::BasicBlock *)> tree;
  tree = [&](unsigned lo, unsigned hi, llvm::BasicBlock *block) {
    b.SetInsertPoint(block);
    if (lo == hi) {
      b.CreateBr(invalid);
      return;
    }
    auto mid = lo + (hi - lo) / 2;
    const auto &r = ranges[mid];
    auto *left = llvm::BasicBlock::Create(c, "lower", map);
    auto *not_left = llvm::BasicBlock::Create(c, "not.lower", map);
    b.CreateCondBr(b.CreateICmpULT(address, b.getInt32(r.address)), left,
                   not_left);
    tree(lo, mid, left);
    b.SetInsertPoint(not_left);
    auto *offset = b.CreateSub(address, b.getInt32(r.address));
    auto *hit = llvm::BasicBlock::Create(c, "hit", map);
    auto *right = llvm::BasicBlock::Create(c, "upper", map);
    b.CreateCondBr(b.CreateICmpULT(offset, b.getInt32(r.length)), hit, right);
    b.SetInsertPoint(hit);
    auto *extent = b.CreateICmpULE(map->getArg(3),
                                   b.CreateSub(b.getInt32(r.length), offset));
    auto *permission = b.CreateICmpEQ(
        b.CreateAnd(map->getArg(4), b.getInt32(r.flags)), map->getArg(4));
    auto *accepted = llvm::BasicBlock::Create(c, "accepted", map);
    b.CreateCondBr(b.CreateAnd(extent, permission), accepted, invalid);
    b.SetInsertPoint(accepted);
    b.CreateStore(b.CreateAdd(b.getInt32(r.offset), offset), map->getArg(5));
    b.CreateRet(b.getInt32(r.bank));
    tree(mid + 1, hi, right);
  };
  tree(0, ranges.size(), start);
  llvm::DenseMap<llvm::Function *, llvm::Function *> replacements;
  replacements[original] = map;
  auto clone = [&](llvm::Function *source) {
    llvm::ValueToValueMapTy values;
    auto *copy = llvm::CloneFunction(source, values);
    copy->setName(source->getName() + "_" + suffix);
    copy->setLinkage(llvm::GlobalValue::InternalLinkage);
    for (auto &i : llvm::instructions(copy))
      if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
        if (auto *target = call->getCalledFunction();
            target && replacements.contains(target))
          call->setCalledFunction(replacements.lookup(target));
    replacements[source] = copy;
    return copy;
  };
  clone(raw_read);
  clone(raw_write);
  return {clone(read), clone(write)};
}
// Propagate the instruction's fixed access width through the private C chain.
// Keep source checks and error precedence in C; LLVM can fold byte loops and
// width dispatch without assuming arbitrary incoming register addresses.
inline llvm::Function *specialize_memory_width(llvm::Function *source,
                                               unsigned width) {
  auto &m = *source->getParent();
  const auto name = source->getName().str() + "_w" + std::to_string(width);
  if (auto *existing = m.getFunction(name))
    return existing;
  llvm::ValueToValueMapTy values;
  auto *copy = llvm::CloneFunction(source, values);
  copy->setName(name);
  copy->setLinkage(llvm::GlobalValue::InternalLinkage);
  const unsigned index =
      source->getName().starts_with("reemotion_map_specialized_")    ? 3
      : source->getName().starts_with("reemotion_ee_address_status") ? 2
                                                                     : 4;
  copy->getArg(index)->replaceAllUsesWith(
      llvm::ConstantInt::get(copy->getArg(index)->getType(), width));
  for (auto &i : llvm::instructions(copy))
    if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
      if (auto *target = call->getCalledFunction();
          target &&
          (target->getName().starts_with("reemotion_stub_read_static_v1_") ||
           target->getName().starts_with("reemotion_stub_write_static_v1_") ||
           target->getName().starts_with("reemotion_map_specialized_")))
        call->setCalledFunction(specialize_memory_width(target, width));
  return copy;
}

// Private native-invocation snapshot, never a guest/container ABI structure.
// Backing pointers and shape are stable until a checked CPU handoff; Status
// itself remains live through the captured COP0 pointer.
inline llvm::StructType *memory_binding_type(llvm::LLVMContext &c) {
  auto *type = llvm::StructType::getTypeByName(c, "reemotion.BoundMemory");
  if (!type) {
    type = llvm::StructType::create(c, "reemotion.BoundMemory");
    auto *ptr = llvm::PointerType::getUnqual(c);
    type->setBody(
        {ptr, ptr, ptr, llvm::Type::getInt1Ty(c), llvm::Type::getInt1Ty(c)});
  }
  return type;
}
inline llvm::FunctionType *bound_memory_signature(llvm::Function *f,
                                                  bool write) {
  auto *type = f->getFunctionType();
  if (type->getNumParams() == (write ? 8u : 7u))
    return type;
  llvm::SmallVector<llvm::Type *, 8> parameters(type->params());
  parameters.push_back(llvm::PointerType::getUnqual(f->getContext()));
  return llvm::FunctionType::get(type->getReturnType(), parameters, false);
}

// Fast checked ordinary-RAM entry, with the existing complete C chain retained
// for every failed proof. All checks happen before any backing access.
inline llvm::Function *
specialize_ram_width(llvm::Function *fallback, unsigned width, bool write,
                     std::span<const ReEmotionMappingRangeV1> ranges,
                     bool scratchpad = false, bool bound = false) {
  // Require a complete mapping for the chosen backing. Overlapping stages
  // retain their first-match C decision tree.
  std::uint64_t end = 0;
  bool found = false;
  const std::uint32_t base = scratchpad ? 0x70000000U : 0;
  const std::uint32_t bytes =
      scratchpad ? REEMOTION_STUB_SPR_BYTES : REEMOTION_STUB_RAM_BYTES;
  std::vector<ReEmotionMappingRangeV1> ordered(ranges.begin(), ranges.end());
  std::sort(ordered.begin(), ordered.end(),
            [](auto &a, auto &b) { return a.address < b.address; });
  for (const auto &r : ordered) {
    if (!r.length || r.address < end)
      return fallback;
    end = std::uint64_t(r.address) + r.length;
    if (r.address == base && r.length == bytes &&
        r.bank == (scratchpad ? 2 : 1) && !r.offset &&
        (r.flags & (write ? 2 : 4)))
      found = true;
  }
  if (!found)
    return fallback;
  auto &m = *fallback->getParent();
  const auto name = fallback->getName().str() + (scratchpad ? "_spr" : "_ram") +
                    (bound ? "_bound" : "");
  if (auto *f = m.getFunction(name))
    return f;
  auto &c = m.getContext();
  auto *f =
      llvm::Function::Create(bound ? bound_memory_signature(fallback, write)
                                   : fallback->getFunctionType(),
                             llvm::GlobalValue::InternalLinkage, name, m);
  f->addFnAttr(llvm::Attribute::AlwaysInline);
  f->addFnAttr(llvm::Attribute::NoUnwind);
  llvm::IRBuilder<> b(llvm::BasicBlock::Create(c, "entry", f));
  auto *slow = llvm::BasicBlock::Create(c, "fallback", f);
  auto *check = llvm::BasicBlock::Create(c, "ram.address", f);
  auto *ptr = b.getPtrTy();
  auto *i32 = b.getInt32Ty();
  auto *i128 = b.getInt128Ty();
  auto load = [&](llvm::Type *type, llvm::Value *base, unsigned offset) {
    auto *value =
        b.CreateLoad(type, b.CreateConstGEP1_64(b.getInt8Ty(), base, offset));
    value->setMetadata("reemotion.host.control", llvm::MDNode::get(c, {}));
    return value;
  };
  auto *owner = f->getArg(0);
  auto *address = f->getArg(3);
  auto *offset = scratchpad ? b.CreateSub(address, b.getInt64(base)) : address;
  auto *low = b.CreateICmpULE(offset, b.getInt64(bytes - width));
  auto *aligned = b.CreateICmpEQ(b.CreateAnd(address, b.getInt64(width - 1)),
                                 b.getInt64(0));
  b.CreateCondBr(
      bound ? b.CreateAnd(low, aligned)
            : b.CreateAnd(b.CreateIsNotNull(owner), b.CreateAnd(low, aligned)),
      check, slow);
  b.SetInsertPoint(check);
  llvm::Value *ram = nullptr, *valid = nullptr;
  if (bound) {
    auto *binding = f->getArg(f->arg_size() - 1);
    auto *binding_type = memory_binding_type(c);
    auto field = [&](unsigned index) {
      auto *value =
          b.CreateLoad(binding_type->getElementType(index),
                       b.CreateStructGEP(binding_type, binding, index));
      value->setMetadata("reemotion.host.control", llvm::MDNode::get(c, {}));
      return value;
    };
    auto *status = b.CreateCall(
        m.getFunction("reemotion_stub_bound_ram_admitted_v1"), {field(2)});
    auto *backing_check = llvm::BasicBlock::Create(c, "ram.backing", f);
    b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), backing_check, slow);
    b.SetInsertPoint(backing_check);
    ram = field(scratchpad ? 1 : 0);
    valid = b.CreateAnd(b.CreateIsNotNull(ram), field(write ? 4 : 3));
  } else {
    auto *status = b.CreateCall(
        m.getFunction("reemotion_stub_low_ram_admitted_v1"), {owner});
    auto *view_check = llvm::BasicBlock::Create(c, "ram.view", f);
    b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), view_check, slow);
    b.SetInsertPoint(view_check);
    auto *view = load(ptr, owner, offsetof(ReEmotionMachineV1, memory));
    auto *backing_check = llvm::BasicBlock::Create(c, "ram.backing", f);
    b.CreateCondBr(b.CreateIsNotNull(view), backing_check, slow);
    b.SetInsertPoint(backing_check);
    ram = load(ptr, view,
               scratchpad ? offsetof(ReEmotionMemoryViewV1, scratchpad)
                          : offsetof(ReEmotionMemoryViewV1, ram));
    auto *reserved = load(i32, view, offsetof(ReEmotionMemoryViewV1, reserved));
    valid = b.CreateAnd(b.CreateIsNotNull(ram),
                        b.CreateICmpEQ(reserved, b.getInt32(0)));
    if (write) {
      auto *count =
          load(i32, view, offsetof(ReEmotionMemoryViewV1, protected_count));
      auto *protected_ranges =
          load(ptr, view, offsetof(ReEmotionMemoryViewV1, protected_ranges));
      valid =
          b.CreateAnd(valid, b.CreateOr(b.CreateICmpEQ(count, b.getInt32(0)),
                                        b.CreateIsNotNull(protected_ranges)));
    } else
      valid = b.CreateAnd(valid, b.CreateIsNotNull(f->getArg(5)));
  }
  auto *access = llvm::BasicBlock::Create(c, "ram.access", f);
  b.CreateCondBr(valid, access, slow);
  b.SetInsertPoint(access);
  auto *target = b.CreateGEP(b.getInt8Ty(), ram, offset);
  auto *type = llvm::IntegerType::get(c, width * 8);
  if (write) {
    llvm::Value *bits = f->getArg(5);
    if (width == 16)
      bits = b.CreateOr(b.CreateZExt(bits, i128),
                        b.CreateShl(b.CreateZExt(f->getArg(6), i128), 128 / 2));
    else if (width < 8)
      bits = b.CreateTrunc(bits, type);
    b.CreateAlignedStore(bits, target, llvm::Align(1))
        ->setMetadata("reemotion.guest.backing", llvm::MDNode::get(c, {}));
  } else {
    auto *bits = b.CreateAlignedLoad(type, target, llvm::Align(1));
    bits->setMetadata("reemotion.guest.backing", llvm::MDNode::get(c, {}));
    b.CreateStore(width == 16 ? static_cast<llvm::Value *>(bits)
                              : b.CreateZExt(bits, i128),
                  f->getArg(5));
  }
  b.CreateRet(b.getInt32(0));
  b.SetInsertPoint(slow);
  llvm::SmallVector<llvm::Value *, 8> args;
  for (auto &a : f->args())
    args.push_back(&a);
  args.resize(fallback->arg_size());
  b.CreateRet(b.CreateCall(fallback, args));
  return f;
}

// Preserve the existing low-RAM path as the first test. Scratchpad and the
// two positive uncached RAM mirrors use the same checked physical storage;
// every mapping/permission/extent proof is made from this immutable stage.
inline llvm::Function *
specialize_ordinary_width(llvm::Function *fallback, unsigned width, bool write,
                          std::span<const ReEmotionMappingRangeV1> ranges,
                          bool bound = false) {
  auto *scratch =
      specialize_ram_width(fallback, width, write, ranges, true, bound);
  auto *ram =
      specialize_ram_width(fallback, width, write, ranges, false, bound);
  if (scratch != fallback || ram != fallback) {
    // This width/stage helper is now only a failed-fast-path fallback. Keep
    // its complete checks and MMIO handling shared, out of every guest loop.
    fallback->removeFnAttr(llvm::Attribute::AlwaysInline);
    fallback->removeFnAttr(llvm::Attribute::InlineHint);
    fallback->addFnAttr(llvm::Attribute::NoInline);
    fallback->addFnAttr(llvm::Attribute::Cold);
  }
  auto *next = scratch;
  auto mirror = [&](std::uint32_t base) {
    return std::any_of(ranges.begin(), ranges.end(), [&](const auto &r) {
      return r.address == base && r.length == REEMOTION_STUB_RAM_BYTES &&
             !r.offset && r.bank == 1 && (r.flags & (write ? 2 : 4));
    });
  };
  // A distinct RAM helper proves non-overlap and an equivalent low mapping,
  // including permissions. Rebased failures therefore retain the same status
  // and backing effects, while the guest's original address remains in CPU.
  const bool uncached = ram != fallback && mirror(0x20000000);
  const bool accelerated = ram != fallback && mirror(0x30000000);
  if (uncached || accelerated) {
    auto &m = *fallback->getParent();
    const auto name =
        scratch->getName().str() + "_aliases" + (bound ? "_bound" : "");
    next = m.getFunction(name);
    if (!next) {
      next =
          llvm::Function::Create(bound ? bound_memory_signature(fallback, write)
                                       : fallback->getFunctionType(),
                                 llvm::GlobalValue::InternalLinkage, name, m);
      next->addFnAttr(llvm::Attribute::AlwaysInline);
      next->addFnAttr(llvm::Attribute::NoUnwind);
      llvm::IRBuilder<> b(
          llvm::BasicBlock::Create(m.getContext(), "entry", next));
      llvm::Value *address = next->getArg(3);
      if (uncached && accelerated)
        address = b.CreateAnd(address, b.getInt64(~UINT64_C(0x10000000)));
      auto *offset =
          b.CreateSub(address, b.getInt64(uncached ? 0x20000000 : 0x30000000));
      auto *hit = llvm::BasicBlock::Create(m.getContext(), "mirror", next);
      auto *miss = llvm::BasicBlock::Create(m.getContext(), "fallback", next);
      b.CreateCondBr(
          b.CreateICmpULE(offset, b.getInt64(REEMOTION_STUB_RAM_BYTES - width)),
          hit, miss);
      llvm::SmallVector<llvm::Value *, 8> args;
      for (auto &a : next->args())
        args.push_back(&a);
      b.SetInsertPoint(miss);
      auto miss_args = args;
      miss_args.resize(scratch->arg_size());
      b.CreateRet(b.CreateCall(scratch, miss_args));
      b.SetInsertPoint(hit);
      args[3] = offset;
      b.CreateRet(b.CreateCall(ram, args));
    }
  }
  return next == fallback
             ? ram
             : specialize_ram_width(next, width, write, ranges, false, bound);
}

} // namespace reemotion::aot::detail
