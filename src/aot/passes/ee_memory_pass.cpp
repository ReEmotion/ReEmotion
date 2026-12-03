#include "pipeline.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/static_mapping.hpp"
#include "reemotion/support/logger.hpp"
#include <array>
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/Analysis/LazyValueInfo.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/KnownBits.h>
#include <map>
#include <optional>

namespace reemotion::aot::detail {
namespace {
using llvm::KnownBits;
using Loads = llvm::DenseMap<const llvm::LoadInst *, KnownBits>;
struct Registers {
  std::array<KnownBits, 32> bits;
  Registers() {
    for (auto &b : bits)
      b = KnownBits(64);
  }
  bool operator==(const Registers &) const = default;
};

// Private proof evaluation only. We never replace a Context load, attach an
// alias promise or treat an arbitrary incoming guest register as a constant.
class Expressions {
  const Loads &loads;
  const llvm::DataLayout &layout;
  llvm::DenseMap<llvm::Value *, KnownBits> cache;
  llvm::SmallPtrSet<llvm::Value *, 16> active;

public:
  Expressions(const Loads &l, const llvm::DataLayout &d)
      : loads(l), layout(d) {}
  KnownBits get(llvm::Value *v, unsigned depth = 0) {
    const auto width = v->getType()->getIntegerBitWidth();
    if (depth > 32 || !active.insert(v).second)
      return KnownBits(width);
    struct Leave {
      llvm::SmallPtrSet<llvm::Value *, 16> &set;
      llvm::Value *value;
      ~Leave() { set.erase(value); }
    } leave{active, v};
    if (auto it = cache.find(v); it != cache.end())
      return it->second;
    KnownBits out(width);
    if (auto *n = llvm::dyn_cast<llvm::ConstantInt>(v)) {
      out = KnownBits::makeConstant(n->getValue());
    } else if (auto *load = llvm::dyn_cast<llvm::LoadInst>(v)) {
      if (auto it = loads.find(load); it != loads.end())
        out = it->second;
    } else if (auto *op = llvm::dyn_cast<llvm::BinaryOperator>(v)) {
      auto a = get(op->getOperand(0), depth + 1);
      auto b = get(op->getOperand(1), depth + 1);
      switch (op->getOpcode()) {
      case llvm::Instruction::And:
        out = a & b;
        break;
      case llvm::Instruction::Or:
        out = a | b;
        break;
      case llvm::Instruction::Xor:
        out = a ^ b;
        break;
      case llvm::Instruction::Add:
        out = KnownBits::add(a, b);
        break;
      case llvm::Instruction::Sub:
        out = KnownBits::sub(a, b);
        break;
      case llvm::Instruction::Mul:
        out = KnownBits::mul(a, b);
        break;
      case llvm::Instruction::Shl:
        out = KnownBits::shl(a, b);
        break;
      case llvm::Instruction::LShr:
        out = KnownBits::lshr(a, b);
        break;
      case llvm::Instruction::AShr:
        out = KnownBits::ashr(a, b);
        break;
      default:
        break;
      }
    } else if (auto *cast = llvm::dyn_cast<llvm::CastInst>(v)) {
      if (cast->getOperand(0)->getType()->isIntegerTy()) {
        auto a = get(cast->getOperand(0), depth + 1);
        switch (cast->getOpcode()) {
        case llvm::Instruction::Trunc:
          out = a.trunc(width);
          break;
        case llvm::Instruction::ZExt:
          out = a.zext(width);
          break;
        case llvm::Instruction::SExt:
          out = a.sext(width);
          break;
        default:
          break;
        }
      }
    } else if (auto *select = llvm::dyn_cast<llvm::SelectInst>(v)) {
      auto a = get(select->getTrueValue(), depth + 1);
      auto b = get(select->getFalseValue(), depth + 1);
      out.Zero = a.Zero & b.Zero;
      out.One = a.One & b.One;
    } else if (auto *phi = llvm::dyn_cast<llvm::PHINode>(v)) {
      bool first = true;
      for (auto &incoming : phi->incoming_values()) {
        auto a = get(incoming.get(), depth + 1);
        if (first) {
          out = a;
          first = false;
        } else {
          out.Zero &= a.Zero;
          out.One &= a.One;
        }
      }
    } else {
      out = llvm::computeKnownBits(v, layout);
    }
    cache.insert_or_assign(v, out);
    return out;
  }
};

// Meet every actual predecessor, including the external resume dispatcher.
// Unknown calls/aliases kill facts; owned GPR-effect facts are not LLVM attrs.
// Bounded convergence failure simply retains the dynamic access path.
Loads context_loads(llvm::Function &f) {
  llvm::AllocaInst *cpu = nullptr;
  for (auto &i : llvm::instructions(f))
    if (auto *a = llvm::dyn_cast<llvm::AllocaInst>(&i);
        a && a->getAllocatedType()->isStructTy() &&
        a->getAllocatedType()->getStructName() ==
            "struct.ReEmotionEeContextV1") {
      if (cpu)
        return Loads{};
      cpu = a;
    }
  if (!cpu || f.size() > 100000)
    return Loads{};
  llvm::DenseMap<const llvm::BasicBlock *, Registers> outputs;
  Loads loads;
  const auto &dl = f.getDataLayout();
  constexpr auto begin = offsetof(ReEmotionEeContextV1, gpr);
  constexpr auto end = begin + sizeof(ReEmotionEeContextV1::gpr);
  llvm::ReversePostOrderTraversal<llvm::Function *> order(&f);
  for (unsigned round = 0; round < 32; ++round) {
    bool changed = false;
    for (auto *bb : order) {
      Registers state;
      bool first = true;
      for (auto *p : llvm::predecessors(bb)) {
        const auto &previous = outputs[p];
        if (first) {
          state = previous;
          first = false;
        } else
          for (unsigned r = 0; r < 32; ++r) {
            state.bits[r].Zero &= previous.bits[r].Zero;
            state.bits[r].One &= previous.bits[r].One;
          }
      }
      for (auto &i : *bb) {
        auto *load = llvm::dyn_cast<llvm::LoadInst>(&i);
        auto *store = llvm::dyn_cast<llvm::StoreInst>(&i);
        if (load || store) {
          auto *pointer =
              load ? load->getPointerOperand() : store->getPointerOperand();
          auto *type =
              load ? load->getType() : store->getValueOperand()->getType();
          int64_t offset = 0;
          auto *base =
              llvm::GetPointerBaseWithConstantOffset(pointer, offset, dl);
          if (base == cpu && offset >= int64_t(begin) &&
              uint64_t(offset) < end && type->isIntegerTy() &&
              type->getIntegerBitWidth() <= 128) {
            const unsigned reg = (offset - begin) / 16;
            const unsigned shift = (offset - begin) % 16 * 8;
            const unsigned width = type->getIntegerBitWidth();
            if (shift + width > 128) {
              state = Registers{};
              continue;
            }
            if (load && !load->isVolatile() && !load->isAtomic()) {
              KnownBits full(128);
              full.insertBits(state.bits[reg], 0);
              auto bits = full.extractBits(width, shift);
              auto it = loads.find(load);
              if (it == loads.end() || !(it->second == bits)) {
                loads.insert_or_assign(load, bits);
                changed = true;
              }
            } else if (store) {
              if (store->isVolatile() || store->isAtomic())
                state = Registers{};
              else if (shift < 64) {
                Expressions values(loads, dl);
                auto bits = values.get(store->getValueOperand());
                const auto n = std::min(width, 64 - shift);
                state.bits[reg].insertBits(bits.extractBits(n, 0), shift);
              }
            }
          } else if (store && (llvm::getUnderlyingObject(pointer) == cpu ||
                               (!llvm::isa<llvm::AllocaInst>(base) &&
                                !llvm::isa<llvm::GlobalVariable>(base)))) {
            state = Registers{};
          }
        } else if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i)) {
          if (auto *intrinsic = llvm::dyn_cast<llvm::IntrinsicInst>(call);
              intrinsic &&
              (intrinsic->getIntrinsicID() == llvm::Intrinsic::lifetime_start ||
               intrinsic->getIntrinsicID() == llvm::Intrinsic::lifetime_end ||
               intrinsic->getIntrinsicID() == llvm::Intrinsic::assume))
            continue;
          auto *facts = call->getMetadata("reemotion.gpr.effects");
          auto *mask = facts && facts->getNumOperands() == 1
                           ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(
                                 facts->getOperand(0))
                           : nullptr;
          if (!mask || mask->getBitWidth() > 32)
            state = Registers{};
          else
            for (unsigned r = 0; r < 32; ++r)
              if (mask->getZExtValue() & (UINT64_C(1) << r))
                state.bits[r] = KnownBits(64);
        }
      }
      auto &previous = outputs[bb];
      if (!(state == previous)) {
        previous = std::move(state);
        changed = true;
      }
    }
    if (!changed)
      return loads;
  }
  return Loads{};
}

using Ranges = std::vector<ReEmotionMappingRangeV1>;
std::optional<Ranges> mapping(llvm::CallInst &call) {
  auto *global = llvm::dyn_cast<llvm::GlobalVariable>(
      call.getArgOperand(1)->stripPointerCasts());
  auto *count = llvm::dyn_cast<llvm::ConstantInt>(call.getArgOperand(2));
  if (!global || !global->isConstant() || !global->hasInitializer() || !count ||
      count->getZExtValue() > 4096 || !global->getValueType()->isArrayTy() ||
      global->getValueType()->getArrayNumElements() != count->getZExtValue())
    return {};
  Ranges ranges;
  for (unsigned i = 0; i < count->getZExtValue(); ++i) {
    auto *row = global->getInitializer()->getAggregateElement(i);
    if (!row || !row->getType()->isStructTy() ||
        row->getType()->getStructNumElements() != 7)
      return {};
    std::array<uint32_t, 7> values{};
    for (unsigned j = 0; j < 7; ++j) {
      auto *n = llvm::dyn_cast_or_null<llvm::ConstantInt>(
          row->getAggregateElement(j));
      if (!n || n->getBitWidth() != 32)
        return {};
      values[j] = n->getZExtValue();
    }
    ranges.push_back({values[0], values[1], values[2], values[3], values[4],
                      values[5], values[6]});
  }
  runtime::StaticMappingPlan plan;
  plan.stages = {runtime::MappingStage{ranges}};
  if (!runtime::validate_static_mapping(plan))
    return {};
  return ranges;
}
struct Access {
  llvm::CallInst *call;
  ReEmotionMappingRangeV1 range;
  unsigned width;
  bool write, aligned;
  std::optional<std::uint64_t> constant;
};

// Preserve original error precedence and COP0 eligibility. The proven mapping
// removes lookup, permission/extent decisions and byte assembly from the hot
// path. Backing pointers remain instance-owned; no host address is baked in.
void lower(Access a, llvm::Function *eligibility) {
  auto *call = a.call;
  auto &m = *call->getModule();
  auto *f = call->getFunction();
  auto *atom = call->getMetadata("reemotion.atom");
  auto *effects = llvm::MDNode::get(
      m.getContext(), llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                          llvm::Type::getInt32Ty(m.getContext()), 0)));
  llvm::IRBuilder<llvm::ConstantFolder, llvm::IRBuilderCallbackInserter> b(
      m.getContext(), llvm::ConstantFolder{},
      llvm::IRBuilderCallbackInserter([&](llvm::Instruction *i) {
        i->setMetadata("reemotion.atom", atom);
        if (llvm::isa<llvm::CallBase>(i))
          i->setMetadata("reemotion.gpr.effects", effects);
      }));
  auto *before = call->getParent();
  auto *next = before->splitBasicBlock(call, "memory.continue");
  before->getTerminator()->eraseFromParent();
  auto *result =
      llvm::PHINode::Create(b.getInt32Ty(), 7, "memory.status", next->begin());
  result->setMetadata("reemotion.atom", atom);
  b.SetInsertPoint(before);
  auto guard = [&](llvm::Value *ok, llvm::Value *failure) {
    auto *from = b.GetInsertBlock();
    auto *accepted =
        llvm::BasicBlock::Create(m.getContext(), "memory.checked", f, next);
    result->addIncoming(failure, from);
    b.CreateCondBr(ok, accepted, next);
    b.SetInsertPoint(accepted);
  };
  auto field = [&](llvm::Value *object, unsigned offset, llvm::Type *type) {
    return b.CreateLoad(type,
                        b.CreateConstGEP1_64(b.getInt8Ty(), object, offset));
  };
  auto *machine = call->getArgOperand(0);
  llvm::Value *address =
      a.constant ? b.getInt64(*a.constant) : call->getArgOperand(3);
  auto *null = llvm::ConstantPointerNull::get(b.getPtrTy());
  guard(b.CreateICmpNE(machine, null), b.getInt32(4));
  llvm::Value *status =
      b.CreateCall(eligibility, {machine, address, b.getInt32(a.width)},
                   "memory.eligibility");
  guard(b.CreateICmpEQ(status, b.getInt32(0)), status);
  if (!a.aligned)
    guard(b.CreateICmpEQ(b.CreateAnd(address, b.getInt64(a.width - 1)),
                         b.getInt64(0)),
          b.getInt32(2));
  auto *view =
      field(machine, offsetof(ReEmotionMachineV1, memory), b.getPtrTy());
  auto *view_ok = b.CreateICmpNE(view, null);
  if (!a.write)
    view_ok =
        b.CreateAnd(view_ok, b.CreateICmpNE(call->getArgOperand(5), null));
  guard(view_ok, b.getInt32(4));
  guard(b.CreateICmpEQ(field(view, offsetof(ReEmotionMemoryViewV1, reserved),
                             b.getInt32Ty()),
                       b.getInt32(0)),
        b.getInt32(4));
  auto *offset = b.CreateAdd(b.CreateSub(b.CreateTrunc(address, b.getInt32Ty()),
                                         b.getInt32(a.range.address)),
                             b.getInt32(a.range.offset));
  if (a.range.bank == 3) {
    if (a.write) {
      auto *lo = call->getArgOperand(5);
      if (a.width < 8)
        lo = b.CreateAnd(lo, b.getInt64((UINT64_C(1) << (a.width * 8)) - 1));
      auto *hi = a.width < 16 ? b.getInt64(0) : call->getArgOperand(6);
      status = b.CreateCall(m.getFunction("reemotion_mmio_write_v1"),
                            {view, b.CreateZExt(offset, b.getInt64Ty()),
                             b.getInt32(a.width), lo, hi});
    } else
      status = b.CreateCall(m.getFunction("reemotion_mmio_read_v1"),
                            {view, b.CreateZExt(offset, b.getInt64Ty()),
                             b.getInt32(a.width), call->getArgOperand(5)});
  } else {
    const unsigned member =
        a.range.bank == 1   ? offsetof(ReEmotionMemoryViewV1, ram)
        : a.range.bank == 2 ? offsetof(ReEmotionMemoryViewV1, scratchpad)
        : a.range.bank == 4 ? offsetof(ReEmotionMemoryViewV1, vu0_micro)
                            : offsetof(ReEmotionMemoryViewV1, vu0_data);
    auto *backing = field(view, member, b.getPtrTy());
    guard(b.CreateICmpNE(backing, null), b.getInt32(4));
    if (a.write) {
      auto *count =
          field(view, offsetof(ReEmotionMemoryViewV1, protected_count),
                b.getInt32Ty());
      auto *ranges =
          field(view, offsetof(ReEmotionMemoryViewV1, protected_ranges),
                b.getPtrTy());
      guard(b.CreateOr(b.CreateICmpEQ(count, b.getInt32(0)),
                       b.CreateICmpNE(ranges, null)),
            b.getInt32(4));
    }
    auto *pointer =
        b.CreateGEP(b.getInt8Ty(), backing,
                    b.CreateZExt(offset, b.getInt64Ty()), "memory.host");
    auto *type = b.getIntNTy(a.width * 8);
    if (a.write) {
      llvm::Value *bits = b.CreateZExtOrTrunc(call->getArgOperand(5), type);
      if (a.width == 16)
        bits = b.CreateOr(
            bits, b.CreateShl(b.CreateZExt(call->getArgOperand(6), type), 64));
      b.CreateAlignedStore(bits, pointer, llvm::Align(1))
          ->setMetadata("reemotion.memory.direct",
                        llvm::MDNode::get(m.getContext(), {}));
    } else {
      auto *bits = b.CreateAlignedLoad(type, pointer, llvm::Align(1));
      bits->setMetadata("reemotion.memory.direct",
                        llvm::MDNode::get(m.getContext(), {}));
      b.CreateAlignedStore(b.CreateZExtOrTrunc(bits, b.getInt128Ty()),
                           call->getArgOperand(5), llvm::Align(1));
    }
    status = b.getInt32(0);
  }
  result->addIncoming(status, b.GetInsertBlock());
  b.CreateBr(next);
  call->replaceAllUsesWith(result);
  call->eraseFromParent();
}
} // namespace

Result<void, LoweringError> run_ee_memory_specialization_pass(llvm::Module &m) {
  llvm::LoopAnalysisManager loops;
  llvm::FunctionAnalysisManager functions;
  llvm::CGSCCAnalysisManager calls;
  llvm::ModuleAnalysisManager modules;
  llvm::PassBuilder builder;
  builder.registerLoopAnalyses(loops);
  builder.registerFunctionAnalyses(functions);
  builder.registerCGSCCAnalyses(calls);
  builder.registerModuleAnalyses(modules);
  builder.crossRegisterProxies(loops, functions, calls, modules);
  std::vector<Access> work;
  std::uint64_t sites_seen = 0, ordinary = 0, mmio = 0;
  std::map<llvm::Value *, std::optional<Ranges>> tables;
  for (auto &f : m) {
    if (f.isDeclaration())
      continue;
    llvm::SmallVector<llvm::CallInst *, 16> sites;
    for (auto &i : llvm::instructions(f))
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
          call && call->getMetadata("reemotion.memory"))
        sites.push_back(call);
    if (sites.empty())
      continue;
    sites_seen += sites.size();
    auto loads = context_loads(f);
    Expressions values(loads, m.getDataLayout());
    auto &lvi = functions.getResult<llvm::LazyValueAnalysis>(f);
    for (auto *site : sites) {
      auto *callee = site->getCalledFunction();
      const bool write = callee && callee->getName().starts_with(
                                       "reemotion_stub_guest_write_static_v1");
      const bool read = callee && callee->getName().starts_with(
                                      "reemotion_stub_guest_read_static_v1");
      auto *ptr = llvm::PointerType::getUnqual(m.getContext());
      auto *i32 = llvm::Type::getInt32Ty(m.getContext());
      auto *i64 = llvm::Type::getInt64Ty(m.getContext());
      auto *signature =
          write ? llvm::FunctionType::get(
                      i32, {ptr, ptr, i32, i64, i32, i64, i64}, false)
                : llvm::FunctionType::get(i32, {ptr, ptr, i32, i64, i32, ptr},
                                          false);
      const bool bound = site->getMetadata("reemotion.memory.binding");
      if (bound) {
        llvm::SmallVector<llvm::Type *, 8> parameters(signature->params());
        parameters.push_back(ptr);
        signature = llvm::FunctionType::get(i32, parameters, false);
      }
      if ((!read && !write) ||
          site->arg_size() != (write ? 7u : 6u) + unsigned(bound) ||
          callee->getCallingConv() != llvm::CallingConv::C ||
          callee->getFunctionType() != signature)
        return failure(
            LoweringError{LoweringErrorKind::invalid_ir, 0,
                          "Malformed ordinary memory access marker"});
      auto *width = llvm::dyn_cast<llvm::ConstantInt>(site->getArgOperand(4));
      if (!width || (width->getZExtValue() != 1 && width->getZExtValue() != 2 &&
                     width->getZExtValue() != 4 && width->getZExtValue() != 8 &&
                     width->getZExtValue() != 16))
        continue;
      auto [table, fresh] = tables.try_emplace(site->getArgOperand(1));
      if (fresh)
        table->second = mapping(*site);
      auto *count = llvm::dyn_cast<llvm::ConstantInt>(site->getArgOperand(2));
      if (!table->second || !count ||
          count->getZExtValue() != table->second->size())
        continue;
      const unsigned bytes = width->getZExtValue();
      auto known = values.get(site->getArgOperand(3));
      auto range = llvm::ConstantRange::fromKnownBits(known, false)
                       .intersectWith(lvi.getConstantRange(
                           site->getArgOperand(3), site, false));
      if (range.isEmptySet())
        continue;
      auto lo = range.getUnsignedMin().getZExtValue();
      auto hi = range.getUnsignedMax().getZExtValue();
      for (const auto &r : *table->second) {
        bool contained = false;
        for (std::uint64_t high : {UINT64_C(0), UINT64_C(0xffffffff00000000)}) {
          if (high && r.address < 0x80000000)
            continue;
          const auto start = high | r.address;
          contained |= lo >= start && hi - start <= r.length &&
                       bytes <= r.length && hi <= start + r.length - bytes;
        }
        if (!contained || (r.flags & (write ? 2u : 4u)) == 0)
          continue;
        work.push_back(
            {site, r, bytes, write,
             (known.Zero.getZExtValue() & (bytes - 1)) == bytes - 1,
             lo == hi ? std::optional<std::uint64_t>(lo) : std::nullopt});
        break;
      }
    }
  }
  auto *eligibility = m.getFunction("reemotion_ee_address_status");
  if (!work.empty() && (!eligibility || eligibility->arg_size() != 3 ||
                        !eligibility->getReturnType()->isIntegerTy(32)))
    return failure(LoweringError{
        LoweringErrorKind::invalid_ir, 0,
        "Memory specialization requires the checked COP0 helper"});
  if (!work.empty() && (!m.getDataLayout().isLittleEndian() ||
                        m.getDataLayout().getPointerSizeInBits() != 64))
    return failure(
        LoweringError{LoweringErrorKind::invalid_ir, 0,
                      "Memory specialization requires little-endian LP64"});
  for (const auto &access : work)
    if (access.range.bank == 3) {
      auto *provider = m.getFunction(access.write ? "reemotion_mmio_write_v1"
                                                  : "reemotion_mmio_read_v1");
      if (!provider || provider->arg_size() != (access.write ? 5u : 4u) ||
          !provider->getReturnType()->isIntegerTy(32))
        return failure(LoweringError{
            LoweringErrorKind::invalid_ir, 0,
            "Memory specialization requires the existing MMIO interface"});
    }
  for (auto access : work)
    lower(access, eligibility);
  for (const auto &access : work)
    (access.range.bank == 3 ? mmio : ordinary)++;
  if (sites_seen)
    support::log(
        support::LogLevel::info, "aot",
        "Memory specialization; sites={} ordinary={} mmio={} dynamic={}",
        sites_seen, ordinary, mmio, sites_seen - work.size());
  return {};
}
} // namespace reemotion::aot::detail
