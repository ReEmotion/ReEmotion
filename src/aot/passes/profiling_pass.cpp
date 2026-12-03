#include "pipeline.hpp"
#include "reemotion/runtime/profiling_abi.h"
#include "reemotion/support/logger.hpp"
#include <algorithm>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <vector>

namespace reemotion::aot::detail {
namespace {

unsigned boundary(llvm::StringRef name) {
  if (name == "reemotion_mmio_read_v1")
    return REEMOTION_PROFILE_MMIO_READ;
  if (name == "reemotion_mmio_write_v1")
    return REEMOTION_PROFILE_MMIO_WRITE;
  if (name == "reemotion_ee_clock_v2" || name == "reemotion_ee_intc_wait_v1" ||
      name == "reemotion_ee_poll_wait_v1")
    return REEMOTION_PROFILE_CLOCK;
  if (name == "reemotion_ee_interrupt_v1")
    return REEMOTION_PROFILE_INTERRUPT;
  if (name == "reemotion_ee_syscall_v2" || name.starts_with("reemotion_hle_"))
    return REEMOTION_PROFILE_HLE;
  if (name.starts_with("reemotion_vu0_"))
    return REEMOTION_PROFILE_VU0;
  return 0;
}
bool number(llvm::StringRef &name, std::uint64_t &id) {
  const auto digits =
      name.take_while([](char c) { return c >= '0' && c <= '9'; });
  if (digits.empty() || digits.getAsInteger(10, id))
    return false;
  name = name.drop_front(digits.size());
  return true;
}
unsigned helper_site(llvm::StringRef name) {
  if (name == "reemotion_stub_quota_events_slow_v1")
    return 1;
  if (name == "reemotion_integer_effect")
    return 2;
  if (name == "reemotion_mmi_effect")
    return 3;
  if (name == "reemotion_stub_bitstream_refill_v1")
    return 4;
  if (name == "reemotion_stub_entry_v1" ||
      name == "reemotion_stub_relative_entry_v1")
    return 5;
  if (name == "reemotion_stub_syscall_handoff_v1")
    return 6;
  if (name == "reemotion_iop_execute_word_v1")
    return 7;
  return 0;
}
} // namespace
Result<void, LoweringError>
run_profiling_pass(llvm::Module &m, bool accesses,
                   std::span<const std::uint32_t> points, bool helpers) {
  if (points.size() > 4096 ||
      std::any_of(points.begin(), points.end(),
                  [](auto pc) { return pc & 3; }) ||
      (accesses && !points.empty()) ||
      (helpers && (accesses || !points.empty())))
    return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                 "Invalid profiling point selection"});
  auto &context = m.getContext();
  auto *i32 = llvm::Type::getInt32Ty(context);
  auto *i64 = llvm::Type::getInt64Ty(context);
  auto *begin_type = llvm::FunctionType::get(i64, {i32, i64, i32}, false);
  auto *end_type =
      llvm::FunctionType::get(llvm::Type::getVoidTy(context), {i64}, false);
  for (auto [name, type] : {std::pair{"reemotion_profile_begin_v1", begin_type},
                            std::pair{"reemotion_profile_end_v1", end_type}})
    if (auto *f = m.getFunction(name); f && f->getFunctionType() != type)
      return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                   "Conflicting profiling hook signature"});
  // Every native region gets explicit entry/exit timestamp boundaries (no
  // sampling or duration accumulation). Module/region IDs are context; close
  // before musttail to measure transfers without enclosing the tail chain.
  // Insert timestamp calls only after optimization. Default region mode leaves
  // earlier optimizer decisions unchanged; selected-point mode has preserved
  // source arrivals with optimization-visible side-effect markers. Neither
  // mode changes guest accounting. Snapshot original sites.
  std::vector<llvm::Function *> functions;
  for (auto &f : m)
    if (!f.isDeclaration() && !f.hasAvailableExternallyLinkage() &&
        !f.hasFnAttribute("reemotion.profiled.v2"))
      functions.push_back(&f);
  for (auto *f : functions) {
    if (helpers) {
      const unsigned site = helper_site(f->getName());
      if (!site)
        continue;
      llvm::SmallVector<llvm::ReturnInst *, 8> exits;
      for (auto &block : *f)
        if (auto *ret = llvm::dyn_cast<llvm::ReturnInst>(block.getTerminator()))
          exits.push_back(ret);
      llvm::IRBuilder<> b(&*f->getEntryBlock().getFirstInsertionPt());
      auto *token = b.CreateCall(
          m.getOrInsertFunction("reemotion_profile_begin_v1", begin_type),
          {b.getInt32(54), b.getInt64(0), b.getInt32(site)});
      for (auto *ret : exits) {
        llvm::Instruction *at = ret;
        bool tail = false;
        if (auto *call = llvm::dyn_cast_or_null<llvm::CallInst>(
                ret->getPrevNonDebugInstruction());
            call && call->isMustTailCall()) {
          at = call;
          tail = true;
        }
        b.SetInsertPoint(at);
        // The refill status distinguishes admitted fusion from a declined
        // helper which resumes the original CFG. No extra span or new import.
        if (site == 4 && !tail && ret->getReturnValue() &&
            ret->getReturnValue()->getType()->isIntegerTy(32))
          b.CreateCall(
              m.getOrInsertFunction("reemotion_profile_begin_v1", begin_type),
              {b.getInt32(55), b.CreateZExt(ret->getReturnValue(), i64),
               b.getInt32(site)});
        b.CreateCall(
            m.getOrInsertFunction("reemotion_profile_end_v1", end_type),
            {token});
      }
      f->setMemoryEffects(llvm::MemoryEffects::unknown());
      for (auto attr :
           {llvm::Attribute::NoSync, llvm::Attribute::NoFree,
            llvm::Attribute::Speculatable, llvm::Attribute::WillReturn})
        f->removeFnAttr(attr);
      f->addFnAttr("reemotion.profiled.v2");
      support::log(support::LogLevel::debug, "aot",
                   "Profiling helper; site={} function={}", site,
                   f->getName().str());
      continue;
    }
    if (!points.empty()) {
      bool inserted = false;
      std::vector<llvm::CallInst *> markers;
      for (auto &block : *f)
        for (auto &instruction : block)
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction);
              call && call->getIntrinsicID() == llvm::Intrinsic::sideeffect &&
              call->getMetadata("reemotion.profile.point"))
            markers.push_back(call);
      for (auto *marker : markers) {
        auto *metadata = marker->getMetadata("reemotion.profile.point");
        if (metadata->getNumOperands() != 2)
          return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                       "Malformed profiling point marker"});
        auto *owner = llvm::mdconst::dyn_extract<llvm::ConstantInt>(
            metadata->getOperand(0));
        auto *site = llvm::mdconst::dyn_extract<llvm::ConstantInt>(
            metadata->getOperand(1));
        if (!owner || !site || site->getValue().getActiveBits() > 32 ||
            std::find(points.begin(), points.end(), site->getZExtValue()) ==
                points.end())
          return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                       "Malformed profiling point identity"});
        const auto module = owner->getZExtValue(), pc = site->getZExtValue();
        llvm::IRBuilder<> b(marker);
        b.CreateCall(
            m.getOrInsertFunction("reemotion_profile_begin_v1", begin_type),
            {b.getInt32(REEMOTION_PROFILE_EE_POINT), b.getInt64(module),
             b.getInt32(pc)});
        support::log(support::LogLevel::debug, "aot",
                     "Profiling guest point; module={} pc={:#x} function={}",
                     module, pc, f->getName().str());
        inserted = true;
        marker->eraseFromParent();
      }
      if (inserted) {
        f->setMemoryEffects(llvm::MemoryEffects::unknown());
        for (auto attr :
             {llvm::Attribute::NoSync, llvm::Attribute::NoFree,
              llvm::Attribute::Speculatable, llvm::Attribute::WillReturn})
          f->removeFnAttr(attr);
        f->addFnAttr("reemotion.profiled.v2");
      }
      continue;
    }
    std::vector<std::pair<llvm::CallInst *, unsigned>> calls;
    std::vector<llvm::CallInst *> memory;
    for (auto &b : *f)
      for (auto &i : b)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
            call && (call->getMetadata("reemotion.memory.site") ||
                     call->hasFnAttr("reemotion.memory.pc")))
          memory.push_back(call);
    std::vector<llvm::ReturnInst *> returns;
    for (auto &b : *f)
      for (auto &i : b) {
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (auto *target = call->getCalledFunction())
            if (auto kind = boundary(target->getName())) {
              if (call->isMustTailCall())
                return failure(
                    LoweringError{LoweringErrorKind::unsupported, 0,
                                  "Cannot time a musttail Runtime boundary"});
              calls.emplace_back(call, kind);
            }
        if (auto *ret = llvm::dyn_cast<llvm::ReturnInst>(&i))
          returns.push_back(ret);
      }
    auto begin = [&](llvm::Instruction *at, unsigned kind,
                     llvm::Value *identity, llvm::Value *site) {
      llvm::IRBuilder<> b(at);
      return b.CreateCall(
          m.getOrInsertFunction("reemotion_profile_begin_v1", begin_type),
          {b.getInt32(kind), identity, site}, "profile.token");
    };
    auto end = [&](llvm::Instruction *at, llvm::Value *token) {
      llvm::IRBuilder<> b(at);
      // The hook immediately returns for an inactive (zero) token. Keep the
      // original CFG: per-site conditional blocks can make CodeGenPrepare
      // prohibitively expensive on large native regions.
      b.CreateCall(m.getOrInsertFunction("reemotion_profile_end_v1", end_type),
                   {token});
    };
    llvm::StringRef name = f->getName();
    unsigned kind = 0;
    if (name.consume_front("reemotion_lowered_m"))
      kind = REEMOTION_PROFILE_EE_REGION;
    else if (name.consume_front("reemotion_iop_m"))
      kind = REEMOTION_PROFILE_IOP_REGION;
    std::uint64_t module = 0;
    if (kind && number(name, module)) {
      std::uint32_t site = UINT32_MAX;
      auto region = name.find("_region_");
      if (region != llvm::StringRef::npos) {
        name = name.drop_front(region + 8);
        std::uint64_t value;
        if (!number(name, value) || value >= UINT32_MAX)
          return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                       "Invalid profiling region identity"});
        site = static_cast<std::uint32_t>(value);
      }
      auto *token = begin(&*f->getEntryBlock().getFirstInsertionPt(), kind,
                          llvm::ConstantInt::get(i64, module),
                          llvm::ConstantInt::get(i32, site));
      for (auto *ret : returns) {
        llvm::Instruction *at = ret;
        // LLVM requires musttail call/return adjacency. End the outgoing region
        // before transferring to the next, rather than enclosing the tail
        // chain.
        if (auto *call = llvm::dyn_cast_or_null<llvm::CallInst>(
                ret->getPrevNonDebugInstruction());
            call && call->isMustTailCall())
          at = call;
        end(at, token);
      }
    }
    for (auto [call, call_kind] : calls) {
      call->setTailCallKind(llvm::CallInst::TCK_None);
      llvm::Value *identity = llvm::ConstantInt::get(i64, 0);
      if (call_kind == REEMOTION_PROFILE_MMIO_READ ||
          call_kind == REEMOTION_PROFILE_MMIO_WRITE) {
        // The already-computed guest address identifies the register, without
        // adding memory reads or re-evaluating a guest operation.
        if (call->arg_size() < 2)
          return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                       "Missing profiled MMIO address"});
        identity = call->getArgOperand(1);
        if (identity->getType() != i64)
          return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                       "Invalid profiled MMIO address type"});
      }
      auto *token =
          begin(call, call_kind, identity, llvm::ConstantInt::get(i32, 0));
      end(call->getNextNode(), token);
    }
    for (auto *call : memory) {
      if (!accesses)
        continue;
      std::uint32_t v[3]{};
      if (call->hasFnAttr("reemotion.memory.pc")) {
        for (unsigned n = 0; n < 3; ++n) {
          const char *name = n == 0   ? "reemotion.memory.pc"
                             : n == 1 ? "reemotion.memory.width"
                                      : "reemotion.memory.write";
          if (!call->hasFnAttr(name) ||
              call->getFnAttr(name).getValueAsString().getAsInteger(10, v[n]))
            return failure(
                LoweringError{LoweringErrorKind::invalid_ir, 0,
                              "Malformed profiled memory attribute"});
          call->removeFnAttr(name);
        }
      } else {
        auto *md = call->getMetadata("reemotion.memory.site");
        if (md->getNumOperands() != 3)
          return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                       "Malformed profiled memory site"});
        for (unsigned n = 0; n < 3; ++n) {
          auto *c =
              llvm::mdconst::dyn_extract<llvm::ConstantInt>(md->getOperand(n));
          if (!c || c->getBitWidth() > 32)
            return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                         "Malformed profiled memory identity"});
          v[n] = c->getZExtValue();
        }
      }
      llvm::Value *address = nullptr;
      for (unsigned n = 0; n < call->arg_size(); ++n)
        if (call->getAttributes().hasParamAttr(n, "reemotion.memory.address")) {
          address = call->getArgOperand(n);
          call->removeParamAttr(n, "reemotion.memory.address");
          break;
        }
      if (!address && call->hasFnAttr("reemotion.memory.constant")) {
        std::uint64_t value;
        if (!call->getFnAttr("reemotion.memory.constant")
                 .getValueAsString()
                 .getAsInteger(10, value))
          address = llvm::ConstantInt::get(i64, value);
      }
      call->removeFnAttr("reemotion.memory.constant");
      // Original non-optimized test/SSA calls retain their full checked ABI.
      if (!address && call->getMetadata("reemotion.memory.site") &&
          call->arg_size() >= 6)
        address = call->getArgOperand(3);
      if (!address || address->getType() != i64) {
        call->setMetadata("reemotion.memory.site", nullptr);
        continue; // Optimization removed provenance; never invent an address.
      }
      if (v[1] != 1 && v[1] != 2 && v[1] != 4 && v[1] != 8 && v[1] != 16)
        return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                     "Invalid profiled memory width"});
      begin(call,
            (v[2] ? REEMOTION_PROFILE_MEMORY_WRITE
                  : REEMOTION_PROFILE_MEMORY_READ) |
                (v[1] << 16),
            address, llvm::ConstantInt::get(i32, v[0]));
      call->setMetadata("reemotion.memory.site", nullptr);
    }
    f->setMemoryEffects(llvm::MemoryEffects::unknown());
    for (auto attr :
         {llvm::Attribute::NoSync, llvm::Attribute::NoFree,
          llvm::Attribute::Speculatable, llvm::Attribute::WillReturn})
      f->removeFnAttr(attr);
    f->addFnAttr("reemotion.profiled.v2");
  }
  // Imported native declarations and call sites may retain inferred arg-only
  // memory effects. Probes also access owner TLS, so keep those contracts
  // honest if this inspection IR is subsequently consumed by another optimizer.
  for (auto &f : m) {
    const auto name = f.getName();
    if ((helpers && !f.isIntrinsic()) ||
        name.starts_with("reemotion_lowered_m") ||
        name.starts_with("reemotion_iop_m"))
      f.setMemoryEffects(llvm::MemoryEffects::unknown());
    if (helpers && !f.isIntrinsic())
      for (auto attr :
           {llvm::Attribute::NoSync, llvm::Attribute::NoFree,
            llvm::Attribute::Speculatable, llvm::Attribute::WillReturn})
        f.removeFnAttr(attr);
    for (auto &block : f)
      for (auto &instruction : block)
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction))
          if (auto *target = call->getCalledFunction();
              target && (target->hasFnAttribute("reemotion.profiled.v2") ||
                         target->getName().starts_with("reemotion_lowered_m") ||
                         target->getName().starts_with("reemotion_iop_m"))) {
            call->setMemoryEffects(llvm::MemoryEffects::unknown());
            call->removeFnAttr(llvm::Attribute::Speculatable);
          }
  }
  return {};
}
} // namespace reemotion::aot::detail
