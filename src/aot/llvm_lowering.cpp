#include "reemotion/aot/llvm_lowering.hpp"
#include "host_target.hpp"
#include "llvm_module.hpp"
#include "passes/bitstream_pattern.hpp"
#include "passes/pipeline.hpp"
#include "reemotion/ir/static_tlb.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/vu0_abi.h"
#include "static_memory_specialization.hpp"
#include "template/ee_stub.hpp"

#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/SROA.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
#include <llvm/Transforms/Utils/Mem2Reg.h>

#include <algorithm>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SmallVector.h>
#include <mutex>
#include <set>
#include <vector>

namespace reemotion::aot {
namespace {
using O = ps2::EeOpcode;
using detail::EeField;
using llvm::BasicBlock;
using llvm::Value;
bool transfer(O op) { return ps2::ee_has_delay_slot(op); }
bool cop0_helper(O op) {
  return op == O::MFC0 || op == O::MTC0 || op == O::EI || op == O::DI ||
         op == O::TLBWI || op == O::CACHE;
}
bool integer_helper(O op) {
  if (ps2::ee_is_checked_arithmetic(op) || ps2::ee_is_trap(op))
    return true;
  if (ps2::ee_mmi_info(op))
    return true;
  switch (op) {
  case O::ADDI:
  case O::TEQ:
  case O::BREAK:
  case O::MADD:
  case O::PLZCW:
  case O::PMFHL_LW:
  case O::MULT:
  case O::MULTU:
  case O::MULT1:
  case O::MULTU1:
  case O::DIV:
  case O::DIVU:
  case O::DIV1:
  case O::DIVU1:
  case O::MFHI:
  case O::MFLO:
  case O::MFHI1:
  case O::MFLO1:
  case O::MTHI:
  case O::MTLO:
  case O::MTHI1:
  case O::MTLO1:
    return true;
  default:
    return false;
  }
}
bool merge_memory(O op) {
  return op == O::LWL || op == O::LWR || op == O::LDL || op == O::LDR ||
         op == O::SWL || op == O::SWR || op == O::SDL || op == O::SDR;
}
bool scalar_extension(O op) {
  switch (op) {
  case O::AND:
  case O::XORI:
  case O::NOR:
  case O::DADDU:
  case O::DSUBU:
  case O::SLT:
  case O::SLTI:
  case O::SLTIU:
  case O::MOVN:
  case O::MOVZ:
  case O::SLLV:
  case O::SRLV:
  case O::SRA:
  case O::SRAV:
  case O::DSRL:
  case O::DSRLV:
  case O::DSLLV:
  case O::DSRA:
  case O::DSRA32:
  case O::DSRAV:
  case O::LBU:
  case O::LH:
  case O::LHU:
  case O::LWU:
  case O::LQ:
  case O::SQ:
  case O::SH:
  case O::POR:
  case O::PADDUW:
    return true;
  default:
    return false;
  }
}
std::string pc_name(std::uint32_t pc) {
  constexpr char hex[] = "0123456789abcdef";
  std::string name(8, '0');
  for (unsigned i = 0; i < 8; ++i)
    name[7 - i] = hex[(pc >> (4 * i)) & 15];
  return name;
}
// Control values belong to this execution of a slot, not its analysis block.
struct Control {
  std::uint32_t branch_pc{};
  Value *target{};
  bool indirect{};
};
class Lowerer {
  // One guest module becomes one host function. Native regions are formed from
  // guest control flow, not from guessed functions or IR array boundaries.
  const ir::Module &source;
  const runtime::StaticMappingPlan &mapping;
  std::uint32_t phase = 0;
  bool access_coverage{};
  std::span<const std::uint32_t> profiling_points;
  std::vector<llvm::GlobalVariable *> mapping_tables;
  std::vector<llvm::Function *> mapping_reads, mapping_writes;
  Value *mapping_table() { return mapping_tables[phase]; }
  Value *mapping_count() { return n32(mapping.stages[phase].ranges.size()); }
  llvm::LLVMContext &context;
  llvm::Module &module;
  std::uint64_t atom = 0;
  std::uint32_t atom_pc = 0;
  unsigned atom_weight = 0;
  llvm::IRBuilder<llvm::ConstantFolder, llvm::IRBuilderCallbackInserter> b;
  llvm::IntegerType *i32, *i64, *i128;
  llvm::Function *function;
  // machine is the context-free memory view. state is the entry-local clone;
  // shared_state is published only for CPU-observing handoffs and native exits.
  Value *machine, *state, *shared_state;
  Value *instance;
  Value *memory_binding{};
  std::vector<const ir::GuestInstruction *> committed_prefix;
  Value *intc_wait_address{};
  const llvm::MDNode *wait_loop{};
  llvm::DenseMap<std::uint32_t, const llvm::MDNode *> wait_loops;
  llvm::DenseMap<std::uint32_t, std::pair<const llvm::MDNode *, unsigned>>
      bitstream_refills;
  llvm::SmallVector<uint32_t, 64> code_words;
  std::vector<std::pair<llvm::GlobalVariable *, unsigned>> code_blocks;
  llvm::StructType *context_type;
  llvm::AllocaInst *read_bits;
  llvm::AllocaInst *numeric_result;
  llvm::StructType *numeric_type;
  llvm::Function *numeric_helper;
  ps2::Cop1Precision precision;
  Value *fpr(unsigned reg) {
    return b.CreateGEP(context_type, state,
                       {n32(0), n32(detail::fpr), n32(reg)},
                       "fpr_" + std::to_string(reg));
  }
  Value *fpget(unsigned reg) { return b.CreateLoad(i32, fpr(reg)); }
  void fpput(unsigned reg, Value *bits) { b.CreateStore(bits, fpr(reg)); }
  Value *helper_call(const char *name, llvm::ArrayRef<Value *> arguments) {
    auto *helper = module.getFunction(name);
    auto *call = b.CreateCall(helper, arguments);
    // Private analysis facts describe C helpers, not LLVM memory attributes.
    // Unmodeled CPU writes invalidate all GPR knowledge conservatively.
    std::uint32_t writes = 0;
    if (std::find(arguments.begin(), arguments.end(), state) !=
        arguments.end()) {
      const llvm::StringRef helper_name(name);
      writes = helper_name == "reemotion_stub_position_v1" ||
                       helper_name == "reemotion_stub_access_v1"
                   ? 0
               : helper_name == "reemotion_stub_zero_v1" ? 1
                                                         : UINT32_MAX;
    }
    call->setMetadata("reemotion.gpr.effects",
                      llvm::MDNode::get(context, {md(writes)}));
    return call;
  }
  void access_guard(const ir::GuestInstruction &instruction,
                    const Control &control, std::uint64_t required,
                    std::uint64_t enabled, const char *label) {
    auto *status = helper_call("reemotion_stub_access_v1",
                               {state, n64(required), n64(enabled)});
    auto *usable = BasicBlock::Create(context, label, function);
    auto *failed =
        BasicBlock::Create(context, "coprocessor_unavailable", function);
    b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), usable, failed);
    b.SetInsertPoint(failed);
    position(guest_pc(instruction.guest_pc), control);
    publish_context();
    b.CreateRet(status);
    b.SetInsertPoint(usable);
  }
  void cop1_guard(const ir::GuestInstruction &instruction,
                  const Control &control) {
    access_guard(instruction, control,
                 REEMOTION_EE_FPR_MATERIALIZED | REEMOTION_EE_COP1_ACCESS_BOUND,
                 REEMOTION_EE_COP1_ACCESS_ENABLED, "cop1_usable");
  }
  void cop1(const ir::GuestInstruction &instruction, const Control &control) {
    cop1_guard(instruction, control);
    const auto op = instruction.opcode;
    const auto &a = instruction.operands;
    if (op == O::LWC1 || op == O::SWC1) {
      memory(instruction, control);
      return;
    }
    if (op == O::MFC1) {
      put_low64(a[0].index, b.CreateSExt(fpget(a[1].index), i64));
      return;
    }
    if (op == O::MTC1) {
      fpput(a[1].index, low(a[0].index, i32));
      return;
    }
    if (op == O::CFC1) {
      auto *bits = a[1].index == 0
                       ? static_cast<Value *>(n32(ps2::fcr0_profile))
                       : b.CreateOr(b.CreateAnd(get_field(detail::fcsr),
                                                n32(ps2::fcsr_writable)),
                                    n32(ps2::fcsr_fixed));
      put_low64(a[0].index, b.CreateSExt(bits, i64));
      return;
    }
    if (op == O::CTC1) {
      set_field(detail::fcsr,
                b.CreateAnd(low(a[0].index, i32), n32(ps2::fcsr_writable)));
      return;
    }
    const bool accumulator = op == O::ADDA_S || op == O::SUBA_S ||
                             op == O::MULA_S || op == O::MADDA_S ||
                             op == O::MSUBA_S;
    const bool comparison =
        op == O::C_F_S || op == O::C_EQ_S || op == O::C_LT_S || op == O::C_LE_S;
    const unsigned source_index = accumulator || comparison ? 0 : 1;
    auto *fs = fpget(a[source_index].index);
    auto *ft = op == O::SQRT_S ? fs
                               : (instruction.operand_count > source_index + 1
                                      ? fpget(a[source_index + 1].index)
                                      : n32(0));
    auto *acc = get_field(detail::fpu_acc);
    // Capture sources before writeback, including overlapping FPR destinations.
    // The in-module helper returns bits and flags, not CPU context effects.
    auto *call = b.CreateCall(
        numeric_helper,
        {numeric_result, n32(static_cast<uint32_t>(op)), fs, ft, acc});
    call->setAttributes(numeric_helper->getAttributes());
    const auto output = [&](unsigned index) {
      return b.CreateLoad(
          i32, b.CreateStructGEP(numeric_type, numeric_result, index));
    };
    set_field(detail::fcsr,
              b.CreateOr(b.CreateOr(b.CreateAnd(get_field(detail::fcsr),
                                                b.CreateNot(output(1))),
                                    output(2)),
                         output(3)));
    // Comparisons change FCSR only; accumulator variants write ACC instead of
    // the destination position used by ordinary arithmetic operand schemas.
    if (accumulator)
      set_field(detail::fpu_acc, output(0));
    else if (!comparison)
      fpput(a[0].index, output(0));
  }
  llvm::FunctionCallee read, write;
  llvm::Function *sync;
  llvm::StructType *reply_type;
  llvm::AllocaInst *service_reply = nullptr;
  llvm::AllocaInst *vu_reply, *vu_read;
  void copy_context() {
    // Only the shared destination is externally observable. The local clone
    // can be scalarized across ordinary blocks, but every explicit CPU handoff
    // or native exit must materialize the state needed to continue in IR.
    auto *call = b.CreateCall(sync, {shared_state, state});
    call->setAttributes(sync->getAttributes());
    call->setMetadata("reemotion.gpr.effects",
                      llvm::MDNode::get(context, {md(0)}));
  }
  void quota_marker(Value *next_pc = nullptr, const Control &control = {},
                    Value *indirect_target = nullptr, Value *reply = nullptr,
                    const ir::GuestInstruction *single = nullptr) {
    auto *ptr = b.getPtrTy();
    auto marker = module.getOrInsertFunction(
        "reemotion_marker_quota_v1",
        llvm::FunctionType::get(b.getVoidTy(),
                                {ptr, ptr, ptr, ptr, i32, i32, i32, i32, i64},
                                false));
    auto *target = control.target ? control.target : indirect_target;
    auto *call = b.CreateCall(
        marker, {instance, state, shared_state,
                 reply ? reply : llvm::ConstantPointerNull::get(ptr),
                 n32(next_pc != nullptr), next_pc ? next_pc : n32(0),
                 n32(control.target    ? (control.indirect ? 7 : 3)
                     : indirect_target ? 6
                                       : 0),
                 branch_pc(control), target ? target : n64(0)});
    call->setMetadata("reemotion.gpr.effects",
                      llvm::MDNode::get(context, {md(1)}));
    llvm::SmallVector<llvm::Metadata *, 8> records;
    auto add = [&](const ir::GuestInstruction &instruction) {
      records.push_back(llvm::MDNode::get(
          context, {md(static_cast<unsigned>(instruction.opcode)),
                    md(instruction.cost_key), md(instruction.guest_pc)}));
    };
    if (single)
      add(*single);
    else
      for (const auto *instruction : committed_prefix)
        add(*instruction);
    call->setMetadata("reemotion.quota", llvm::MDNode::get(context, records));
  }
  void publish_context() {
    // Mark only the committed prefix on a side exit. The Pass owns accounting.
    if (!committed_prefix.empty())
      quota_marker();
    copy_context();
  }
  void flush_cost(Value *next_pc, const Control &control = {},
                  Value *indirect_target = nullptr) {
    if (!committed_prefix.empty())
      quota_marker(next_pc, control, indirect_target);
    committed_prefix.clear();
  }
  llvm::DenseMap<std::uint64_t, const ir::GuestInstruction *> instructions;
  llvm::DenseMap<std::uint64_t, BasicBlock *> blocks;
  llvm::DenseMap<std::uint64_t, llvm::PHINode *> indirect_dispatchers;
  llvm::DenseSet<std::uint64_t> leaders;
  std::set<std::uint32_t> return_sites;
  llvm::DenseMap<std::uint32_t, std::vector<std::uint32_t>> return_hints;
  std::vector<std::uint64_t> pending;

  Value *guest_base = nullptr;
  Value *guest_pc(std::uint32_t pc) {
    return source.image.relocatable
               ? b.CreateAdd(guest_base, n32(pc), "guest_pc")
               : n32(pc);
  }
  Value *guest_pc64(std::uint32_t pc) {
    return b.CreateZExt(guest_pc(pc), i64);
  }
  Value *branch_pc(const Control &c) {
    return c.target ? guest_pc(c.branch_pc) : n32(0);
  }
  llvm::ConstantInt *n32(std::uint32_t n) {
    return llvm::ConstantInt::get(i32, n);
  }
  llvm::ConstantInt *n64(std::uint64_t n) {
    return llvm::ConstantInt::get(i64, n);
  }
  Value *field(EeField index) {
    // Typed field indices come from the validated C seed. Guest operand widths
    // must never be treated as byte offsets into an opaque context allocation.
    return b.CreateStructGEP(context_type, state, index);
  }
  Value *get_field(EeField index) {
    return b.CreateLoad(context_type->getElementType(index), field(index));
  }
  void set_field(EeField index, Value *value) {
    b.CreateStore(value, field(index));
  }
  Value *register_field(unsigned reg) {
    return b.CreateGEP(context_type, state,
                       {n32(0), n32(detail::gpr), n32(reg)},
                       "gpr_" + std::to_string(reg));
  }
  Value *get(unsigned reg) {
    if (reg)
      return b.CreateLoad(i128, register_field(reg), "r" + std::to_string(reg));
    return llvm::ConstantInt::get(i128, 0);
  }
  Value *low(unsigned reg, llvm::IntegerType *type) {
    return b.CreateTrunc(get(reg), type);
  }
  void put_low64(unsigned reg, Value *value) {
    if (!reg)
      return;
    // Scalar EE writes replace B64 without clearing the packed upper B64.
    // Word operations perform their required sign extension before reaching
    // here.
    const auto mask = llvm::APInt::getHighBitsSet(128, 64);
    auto *high = b.CreateAnd(get(reg), llvm::ConstantInt::get(i128, mask),
                             "preserved_high");
    b.CreateStore(b.CreateOr(high, b.CreateZExt(value, i128)),
                  register_field(reg));
  }
  void zero_register() { helper_call("reemotion_stub_zero_v1", {state}); }
  void position(Value *pc, const Control &control = {},
                Value *indirect_target = nullptr) {
    // Lowering supplies the captured guest boundary; the C helper owns its
    // context representation, including full-width indirect continuation.
    helper_call("reemotion_stub_position_v1",
                {state, pc,
                 n32(indirect_target  ? 6
                     : control.target ? (control.indirect ? 7 : 3)
                                      : 0),
                 branch_pc(control),
                 indirect_target  ? indirect_target
                 : control.target ? control.target
                                  : n64(0)});
  }
  void exit(unsigned reason, Value *pc) {
    zero_register();
    position(pc);
    publish_context();
    b.CreateRet(n32(reason));
  }
  void fetch_guard(Value *address, const Control &control = {},
                   bool indirect_target = false) {
    // Low segments are usable in every admitted mode. High known PCs and full
    // indirect targets still need the shared CPU segment check before
    // execution.
    if (auto *constant = llvm::dyn_cast<llvm::ConstantInt>(address))
      if (constant->getZExtValue() < UINT64_C(0x80000000))
        return;
    auto *status = helper_call("reemotion_stub_fetch_v1", {instance, address});
    auto *done = BasicBlock::Create(context, "fetch_allowed", function);
    auto *failed = BasicBlock::Create(context, "fetch_denied", function);
    b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
    b.SetInsertPoint(failed);
    position(b.CreateTrunc(address, i32), control,
             indirect_target ? address : nullptr);
    publish_context();
    b.CreateRet(status);
    b.SetInsertPoint(done);
  }
  BasicBlock *target(std::uint32_t pc) {
    // Create only required guest edges. Missing instructions publish a Dispatch
    // boundary; block storage order cannot stand in for control-flow analysis.
    const auto key = (std::uint64_t(phase) << 32) | pc;
    const auto found = blocks.find(key);
    if (found != blocks.end())
      return found->second;
    if (instructions.contains(pc)) {
      // Queue each real target once. Emission walks its straight-line region;
      // recursive target discovery must not emit duplicate function bodies.
      auto *block = BasicBlock::Create(
          context,
          "pc_" + pc_name(pc) + (phase ? "_s" + std::to_string(phase) : ""),
          function);
      blocks.try_emplace(key, block);
      pending.push_back(key);
      return block;
    }
    auto *original = b.GetInsertBlock();
    auto *missing =
        BasicBlock::Create(context, "dispatch_" + pc_name(pc), function);
    b.SetInsertPoint(missing);
    const auto saved_cost = committed_prefix;
    committed_prefix
        .clear(); // The incoming edge has already charged its block.
    fetch_guard(guest_pc64(pc));
    exit(1, guest_pc(pc));
    committed_prefix = saved_cost;
    blocks.try_emplace(key, missing);
    b.SetInsertPoint(original);
    return missing;
  }
  void indirect(Value *captured, std::uint32_t return_pc = UINT32_MAX) {
    // UINT32_MAX is DenseMap's empty key, not a guest return instruction.
    // Ordinary indirect branches have no hint; never look up that sentinel.
    if (auto hints = return_pc != UINT32_MAX ? return_hints.find(return_pc)
                                             : return_hints.end();
        hints != return_hints.end()) {
      // Predictions narrow only the common dispatch. Preserve full target
      // fetch validation and keep the shared dispatcher for every other value.
      fetch_guard(captured, {}, true);
      auto *fallback = BasicBlock::Create(context, "return.fallback", function);
      Value *key = captured;
      if (source.image.relocatable) {
        auto *narrow = b.CreateTrunc(captured, i32);
        auto *canonical =
            b.CreateOr(b.CreateICmpEQ(captured, b.CreateZExt(narrow, i64)),
                       b.CreateICmpEQ(captured, b.CreateSExt(narrow, i64)));
        key = b.CreateSelect(canonical,
                             b.CreateZExt(b.CreateSub(narrow, guest_base), i64),
                             n64(UINT64_MAX));
      }
      auto *select = b.CreateSwitch(key, fallback, hints->second.size());
      for (auto pc : hints->second) {
        auto full = std::uint64_t(std::int64_t(std::int32_t(pc)));
        select->addCase(n64(full), target(pc));
      }
      b.SetInsertPoint(fallback);
    }
    auto *origin = b.GetInsertBlock();
    auto [it, inserted] = indirect_dispatchers.try_emplace(phase, nullptr);
    if (inserted) {
      auto *dispatch =
          BasicBlock::Create(context, "indirect_dispatch", function);
      auto *missing =
          BasicBlock::Create(context, "dispatch_indirect", function);
      b.SetInsertPoint(dispatch);
      auto *selected = b.CreatePHI(i64, 0, "captured_indirect_target");
      it->second = selected;
      // Share the stage's return table. Duplicating it at every JR creates a
      // quadratic CFG for large applications. This phi carries only control,
      // never guest registers; each caller has already completed its slot/cost.
      fetch_guard(selected, {}, true);
      Value *key = selected;
      if (source.image.relocatable) {
        auto *narrow = b.CreateTrunc(selected, i32);
        auto *canonical =
            b.CreateOr(b.CreateICmpEQ(selected, b.CreateZExt(narrow, i64)),
                       b.CreateICmpEQ(selected, b.CreateSExt(narrow, i64)));
        key = b.CreateSelect(canonical,
                             b.CreateZExt(b.CreateSub(narrow, guest_base), i64),
                             n64(UINT64_MAX));
      }
      auto *select = b.CreateSwitch(key, missing, return_sites.size());
      for (const auto pc : return_sites) {
        const auto link = static_cast<std::uint64_t>(
            static_cast<std::int64_t>(static_cast<std::int32_t>(pc)));
        select->addCase(n64(link), target(pc));
      }
      b.SetInsertPoint(missing);
      zero_register();
      // The slot is complete. PC is advisory until full B64 validation.
      position(b.CreateTrunc(selected, i32), {}, selected);
      publish_context();
      b.CreateRet(n32(1));
    }
    b.SetInsertPoint(origin);
    b.CreateBr(it->second->getParent());
    it->second->addIncoming(captured, origin);
    // Known continuations and initialized code-pointer candidates share this
    // internal dispatch table; they are not fresh-invocation entries.
  }
  void memory(const ir::GuestInstruction &instruction, const Control &control,
              Value *vector_bits = nullptr) {
    // Helpers may touch RAM or devices, but cannot observe either EE context.
    // Keep successful accesses in this native chain; publish state only on
    // failure.
    const auto op = instruction.opcode;
    const auto reg = instruction.operands[0].index;
    const auto base = instruction.operands[1].index;
    const unsigned width =
        op == O::SB || op == O::LB || op == O::LBU                     ? 1
        : op == O::LH || op == O::LHU || op == O::SH                   ? 2
        : op == O::LD || op == O::SD                                   ? 8
        : op == O::LQC2 || op == O::SQC2 || op == O::LQ || op == O::SQ ? 16
                                                                       : 4;
    auto *address = b.CreateAdd(
        low(base, i64), n64(instruction.operands[2].value), "guest_address");
    // Keep the full B64 effective address. Fixed mapping helpers check whether
    // it is an accepted B32 extension, then check bank/range/alignment; no
    // integer-to-host-pointer conversion is performed by the generated opcode.
    const bool storing = op == O::SB || op == O::SW || op == O::SD ||
                         op == O::SH || op == O::SQ || op == O::SWC1 ||
                         op == O::SQC2;
    if (op == O::LQ || op == O::SQ)
      address = b.CreateAnd(address, n64(~UINT64_C(15)));
    if (op == O::SQ)
      vector_bits = get(reg);
    auto *bits = vector_bits     ? b.CreateTrunc(vector_bits, i64)
                 : op == O::SWC1 ? b.CreateZExt(fpget(reg), i64)
                 : storing       ? low(reg, i64)
                                 : nullptr;
    auto *bits_hi = vector_bits
                        ? b.CreateTrunc(b.CreateLShr(vector_bits, 64), i64)
                        : n64(0);
    if (storing && width < 8)
      bits = b.CreateAnd(bits, n64((UINT64_C(1) << (width * 8)) - 1));
    auto *reader =
        storing || mapping_reads.empty()
            ? nullptr
            : detail::specialize_memory_width(mapping_reads[phase], width);
    auto *writer =
        !storing || mapping_writes.empty()
            ? nullptr
            : detail::specialize_memory_width(mapping_writes[phase], width);
    if (reader && !access_coverage)
      reader = detail::specialize_ordinary_width(
          reader, width, false, mapping.stages[phase].ranges, true);
    if (writer && !access_coverage)
      writer = detail::specialize_ordinary_width(
          writer, width, true, mapping.stages[phase].ranges, true);
    Value *status;
    auto *callee =
        storing
            ? (writer ? writer : llvm::cast<llvm::Function>(write.getCallee()))
            : (reader ? reader : llvm::cast<llvm::Function>(read.getCallee()));
    llvm::SmallVector<Value *, 8> arguments{
        instance, mapping_table(), mapping_count(), address, n32(width)};
    arguments.push_back(storing ? bits : read_bits);
    if (storing)
      arguments.push_back(bits_hi);
    const bool bound = callee->arg_size() == arguments.size() + 1;
    if (bound)
      arguments.push_back(memory_binding);
    status = b.CreateCall(callee, arguments, "access_status");
    auto *access = llvm::cast<llvm::CallInst>(status);
    access->setMetadata("reemotion.memory", llvm::MDNode::get(context, {}));
    if (bound)
      access->setMetadata("reemotion.memory.binding",
                          llvm::MDNode::get(context, {}));
    access->setMetadata("reemotion.memory.site",
                        llvm::MDNode::get(context, {md(instruction.guest_pc),
                                                    md(width), md(storing)}));
    // Memory providers cannot observe the private working Context. Keep this
    // as an owned analysis fact, not an LLVM memory/alias attribute.
    access->setMetadata("reemotion.gpr.effects",
                        llvm::MDNode::get(context, {md(0)}));
    auto *done = BasicBlock::Create(context, "access_completed", function);
    auto *failed = BasicBlock::Create(context, "access_not_started", function);
    b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
    b.SetInsertPoint(failed);
    // Nonzero memory status means the access did not happen. Publish the
    // unretired instruction and captured slot state, not its normal successor;
    // only the success path may write the load destination and continue.
    zero_register();
    position(guest_pc(instruction.guest_pc), control);
    publish_context();
    b.CreateRet(helper_call("reemotion_stub_memory_status_v1", {status}));
    b.SetInsertPoint(done);
    if (!storing && op != O::LQC2) {
      auto *raw = b.CreateLoad(b.getIntNTy(width * 8), read_bits, "raw_read");
      auto *narrow = raw;
      if (op == O::LWC1)
        fpput(reg, narrow);
      else if (op == O::LQ) {
        if (reg)
          b.CreateStore(raw, register_field(reg));
      } else {
        const bool unsign = op == O::LBU || op == O::LHU || op == O::LWU;
        put_low64(reg, width == 8 ? narrow
                       : unsign   ? b.CreateZExt(narrow, i64)
                                  : b.CreateSExt(narrow, i64));
      }
    }
  }
  void cop2(const ir::GuestInstruction &instruction, const Control &control) {
    access_guard(instruction, control, REEMOTION_EE_COP2_ACCESS_BOUND,
                 REEMOTION_EE_COP2_ACCESS_ENABLED, "cop2_usable");
    const auto op = instruction.opcode;
    const auto &a = instruction.operands;
    // Synchronous VU calls observe only the memory view/device state. Success
    // keeps this native EE call chain and local registers; unlike HLE they do
    // not publish or reload the CPU context.
    Value *status;
    if (op == O::LQC2 || op == O::QMTC2) {
      Value *raw;
      if (op == O::LQC2) {
        memory(instruction, control);
        raw = b.CreateLoad(i128, read_bits);
      } else
        raw = get(a[0].index);
      status = b.CreateCall(
          module.getFunction("reemotion_stub_vu0_vector_write_v1"),
          {machine, n32(op == O::LQC2 ? a[0].index : a[1].index),
           n32(op == O::LQC2 ? 0 : static_cast<uint32_t>(a[2].value)),
           b.CreateTrunc(raw, i64), b.CreateTrunc(b.CreateLShr(raw, 64), i64)});
    } else if (op == O::QMFC2 || op == O::SQC2) {
      b.CreateStore(llvm::ConstantInt::get(i128, 0), read_bits);
      status = b.CreateCall(
          module.getFunction("reemotion_stub_vu0_vector_read_v1"),
          {machine, n32(op == O::SQC2 ? a[0].index : a[1].index),
           n32(op == O::SQC2 ? 0 : static_cast<uint32_t>(a[2].value)),
           read_bits});
    } else if (ps2::ee_is_vu_misc_macro(op)) {
      const auto kind = REEMOTION_VU_MACRO_IADDI +
                        static_cast<std::uint32_t>(op) - 0x01000100;
      std::uint32_t destination = a[0].index, source = a[1].index, target = 0,
                    mask = static_cast<std::uint32_t>(a[2].value);
      if (op == O::VIADDI) {
        target = mask & 31;
        mask = 0;
      } else if (op == O::VRGET || op == O::VRNEXT) {
        source = 0;
        mask = static_cast<std::uint32_t>(a[1].value);
      } else if (op == O::VRINIT || op == O::VRXOR) {
        destination = 0;
        source = a[0].index;
        mask = static_cast<std::uint32_t>(a[1].value);
      } else if (op == O::VCLIP) {
        destination = 0;
        source = a[0].index;
        target = a[1].index;
      }
      status = b.CreateCall(module.getFunction("reemotion_stub_vu0_macro_v1"),
                            {machine, n32(kind), n32(destination), n32(source),
                             n32(target), n32(mask)});
    } else if (ps2::ee_is_vu_unary_macro(op) || op == O::VNOP) {
      const auto id = static_cast<std::uint32_t>(op);
      const bool ftoi = id >= 0x010000f3 && id <= 0x010000f6;
      const bool itof = id >= 0x010000f7 && id <= 0x010000fa;
      const auto kind = op == O::VABS    ? REEMOTION_VU_MACRO_ABS
                        : ftoi           ? REEMOTION_VU_MACRO_FTOI
                        : itof           ? REEMOTION_VU_MACRO_ITOF
                        : op == O::VMOVE ? REEMOTION_VU_MACRO_MOVE
                        : op == O::VMR32 ? REEMOTION_VU_MACRO_MR32
                                         : REEMOTION_VU_MACRO_NOP;
      constexpr std::uint32_t scales[]{0, 4, 12, 15};
      const auto scale = ftoi   ? scales[id - 0x010000f3]
                         : itof ? scales[id - 0x010000f7]
                                : 0;
      const bool nop = op == O::VNOP;
      status = b.CreateCall(module.getFunction("reemotion_stub_vu0_macro_v1"),
                            {machine, n32(kind), n32(nop ? 0 : a[0].index),
                             n32(nop ? 0 : a[1].index), n32(scale),
                             n32(nop ? 0 : a[2].value)});
    } else if (ps2::ee_is_vu_q_macro(op)) {
      const bool sqrt = op == O::VSQRT, wait = op == O::VWAITQ;
      const auto kind = op == O::VDIV ? REEMOTION_VU_MACRO_DIV
                        : sqrt        ? REEMOTION_VU_MACRO_SQRT
                        : wait        ? REEMOTION_VU_MACRO_WAITQ
                                      : REEMOTION_VU_MACRO_RSQRT;
      status =
          b.CreateCall(module.getFunction("reemotion_stub_vu0_macro_v1"),
                       {machine, n32(kind), n32(sqrt || wait ? 0 : a[1].value),
                        n32(sqrt || wait ? 0 : a[0].index),
                        n32(wait ? 0 : a[sqrt ? 0 : 2].index),
                        n32(wait ? 0 : a[sqrt ? 1 : 3].value)});
    } else if (ps2::ee_is_vu_macro(op)) {
      const auto base = ps2::ee_vu_macro_base(op);
      const auto kind = base == O::VSUB      ? REEMOTION_VU_MACRO_SUB
                        : base == O::VOPMULA ? REEMOTION_VU_MACRO_OPMULA
                        : base == O::VOPMSUB ? REEMOTION_VU_MACRO_OPMSUB
                        : base == O::VMADD   ? REEMOTION_VU_MACRO_MADD
                        : base == O::VMSUB   ? REEMOTION_VU_MACRO_MSUB
                        : base == O::VADDA   ? REEMOTION_VU_MACRO_ADDA
                        : base == O::VSUBA   ? REEMOTION_VU_MACRO_SUBA
                        : base == O::VMULA   ? REEMOTION_VU_MACRO_MULA
                        : base == O::VMADDA  ? REEMOTION_VU_MACRO_MADDA
                        : base == O::VMSUBA  ? REEMOTION_VU_MACRO_MSUBA
                        : base == O::VADD    ? REEMOTION_VU_MACRO_ADD
                        : base == O::VMUL    ? REEMOTION_VU_MACRO_MUL
                        : base == O::VMAX    ? REEMOTION_VU_MACRO_MAX
                        : base == O::VMINI   ? REEMOTION_VU_MACRO_MINI
                        : base == O::VISUB   ? REEMOTION_VU_MACRO_ISUB
                        : base == O::VIAND   ? REEMOTION_VU_MACRO_IAND
                        : base == O::VIOR    ? REEMOTION_VU_MACRO_IOR
                        : base == O::VIADD   ? REEMOTION_VU_MACRO_IADD
                        : base == O::VSQI    ? REEMOTION_VU_MACRO_SQI
                                             : REEMOTION_VU_MACRO_ISWR;
      const bool acc = ps2::ee_is_vu_acc_macro(op);
      const auto component = ps2::ee_vu_macro_component(op);
      const auto operation = kind | ((component < 4   ? component + 1
                                      : component > 4 ? component
                                                      : 0)
                                     << 8);
      status =
          b.CreateCall(module.getFunction("reemotion_stub_vu0_macro_v1"),
                       {machine, n32(operation), n32(acc ? 0 : a[0].index),
                        n32(acc ? a[0].index : a[1].index),
                        n32(component > 4 ? 0
                            : acc         ? a[1].index
                            : ps2::ee_is_vu_vector_macro(op) ||
                                    ps2::ee_is_vu_integer_macro(op)
                                ? a[2].index
                                : 0),
                        n32(static_cast<std::uint32_t>(
                            ps2::ee_is_vu_vector_macro(op)    ? a[3].value
                            : ps2::ee_is_vu_integer_macro(op) ? 0
                                                              : a[2].value))});
    } else if (op == O::VCALLMSR) {
      status = helper_call("reemotion_stub_vu0_start_register_v1",
                           {machine, vu_reply});
    } else if (op == O::VCALLMS)
      status = b.CreateCall(
          module.getFunction("reemotion_stub_vu0_start_v1"),
          {machine, n32(static_cast<uint32_t>(a[0].value) * 8), vu_reply});
    else if (op == O::CTC2)
      status = b.CreateCall(module.getFunction("reemotion_stub_vu0_write_v1"),
                            {machine, n32(a[1].index),
                             n32(static_cast<uint32_t>(a[2].value)),
                             low(a[0].index, i32)});
    else
      status = b.CreateCall(module.getFunction("reemotion_stub_vu0_read_v1"),
                            {machine, n32(a[1].index),
                             n32(static_cast<uint32_t>(a[2].value)), vu_read});
    auto *done = BasicBlock::Create(context, "vu0_completed", function);
    auto *failed = BasicBlock::Create(context, "vu0_failed", function);
    b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
    b.SetInsertPoint(failed);
    position(guest_pc(instruction.guest_pc), control);
    publish_context();
    // Only Unsupported guarantees no start effects; all other errors terminate.
    // LQC2 has already completed a memory read, possibly with a device effect.
    // No subsequent VF failure is retryable, even a provider's NotStarted.
    b.CreateRet(helper_call("reemotion_stub_vu_status_v1",
                            {status, n32(op == O::LQC2)}));
    b.SetInsertPoint(done);
    if (op == O::CFC2)
      put_low64(a[0].index, b.CreateSExt(b.CreateLoad(i32, vu_read), i64));
    else if (op == O::QMFC2 && a[0].index)
      b.CreateStore(b.CreateLoad(i128, read_bits), register_field(a[0].index));
    else if (op == O::SQC2)
      memory(instruction, control, b.CreateLoad(i128, read_bits));
  }
  void syscall(const ir::GuestInstruction &instruction,
               const Control &control) {
    position(guest_pc(instruction.guest_pc), control);
    flush_cost(nullptr);
    // The stub owns publish/call/reload and validates the captured
    // continuation. Lowering places the handoff and marks its committed outcome
    // for the quota Pass.
    auto *ptr = b.getPtrTy();
    auto marker = module.getOrInsertFunction(
        "reemotion_marker_syscall_v1",
        llvm::FunctionType::get(i32, {ptr, ptr, ptr, i32, i32, ptr}, false));
    auto *action = b.CreateCall(
        marker, {instance, state, shared_state,
                 n32(static_cast<std::uint32_t>(instruction.operands[0].value)),
                 low(3, i32), service_reply});
    action->setMetadata(
        "reemotion.syscall",
        llvm::MDNode::get(context,
                          {md(instruction.guest_pc), md(phase),
                           md(static_cast<unsigned>(instruction.opcode))}));
    quota_marker(nullptr, {}, nullptr, service_reply, &instruction);
    auto *resumed = BasicBlock::Create(context, "syscall_resumed", function);
    auto *exited = BasicBlock::Create(context, "syscall_exit", function);
    b.CreateCondBr(b.CreateICmpEQ(action, n32(0)), resumed, exited);
    b.SetInsertPoint(exited);
    publish_context();
    b.CreateRet(action);
    b.SetInsertPoint(resumed);
  }
  bool multiply_mmi(const ir::GuestInstruction &instruction,
                    const Control &control) {
    const auto op = instruction.opcode;
    const bool word = op == O::PMULTW || op == O::PMULTUW || op == O::PMADDW ||
                      op == O::PMADDUW || op == O::PMSUBW;
    const bool half = op == O::PMULTH || op == O::PMADDH || op == O::PMSUBH ||
                      op == O::PHMADH || op == O::PHMSBH;
    if (!word && !half)
      return false;
    access_guard(instruction, control, 2, 2, "mmi_accumulators");
    const auto &args = instruction.operands;
    auto *words = llvm::FixedVectorType::get(i32, 4);
    auto *wide = llvm::FixedVectorType::get(i64, 2);
    auto pair = [&](EeField low, EeField high) {
      return b.CreateOr(b.CreateZExt(get_field(low), i128),
                        b.CreateShl(b.CreateZExt(get_field(high), i128), 64));
    };
    auto *lo = b.CreateBitCast(pair(detail::lo0, detail::lo1), words);
    auto *hi = b.CreateBitCast(pair(detail::hi0, detail::hi1), words);
    llvm::Value *newlo{}, *newhi{}, *result{};
    if (word) {
      auto *a = b.CreateShuffleVector(
          b.CreateBitCast(get(args[1].index), words), {0, 2});
      auto *v = b.CreateShuffleVector(
          b.CreateBitCast(get(args[2].index), words), {0, 2});
      const bool unsign = op == O::PMULTUW || op == O::PMADDUW;
      auto *product =
          b.CreateMul(unsign ? b.CreateZExt(a, wide) : b.CreateSExt(a, wide),
                      unsign ? b.CreateZExt(v, wide) : b.CreateSExt(v, wide));
      auto *low = b.CreateZExt(b.CreateShuffleVector(lo, {0, 2}), wide);
      auto *high = b.CreateShl(
          b.CreateZExt(b.CreateShuffleVector(hi, {0, 2}), wide), 32);
      auto *accum = b.CreateOr(low, high);
      result = op == O::PMADDW || op == O::PMADDUW ? b.CreateAdd(accum, product)
               : op == O::PMSUBW                   ? b.CreateSub(accum, product)
                                                   : product;
      auto *halves = llvm::FixedVectorType::get(i32, 2);
      newlo = b.CreateSExt(b.CreateTrunc(result, halves), wide);
      newhi =
          b.CreateSExt(b.CreateTrunc(b.CreateLShr(result, 32), halves), wide);
    } else {
      auto *halves = llvm::FixedVectorType::get(b.getInt16Ty(), 8);
      auto *products_type = llvm::FixedVectorType::get(i32, 8);
      auto *a = b.CreateSExt(b.CreateBitCast(get(args[1].index), halves),
                             products_type);
      auto *v = b.CreateSExt(b.CreateBitCast(get(args[2].index), halves),
                             products_type);
      auto *products = b.CreateMul(a, v);
      llvm::Value *values = products;
      if (op == O::PMADDH || op == O::PMSUBH) {
        auto *accum = b.CreateShuffleVector(lo, hi, {0, 1, 4, 5, 2, 3, 6, 7});
        values = op == O::PMADDH ? b.CreateAdd(accum, products)
                                 : b.CreateSub(accum, products);
      } else if (op == O::PHMADH || op == O::PHMSBH) {
        auto *next = b.CreateShuffleVector(products, {1, 1, 3, 3, 5, 5, 7, 7});
        auto *horizontal = op == O::PHMADH ? b.CreateAdd(products, next)
                                           : b.CreateSub(next, products);
        llvm::SmallVector<llvm::Constant *, 8> even;
        for (unsigned i = 0; i < 8; ++i)
          even.push_back(b.getInt1(!(i & 1)));
        // Retain the established product/complement convention for undefined
        // odd words, independently checked by the literal MMI test vectors.
        values =
            b.CreateSelect(llvm::ConstantVector::get(even), horizontal,
                           op == O::PHMSBH ? b.CreateNot(products) : products);
      }
      newlo = b.CreateShuffleVector(values, {0, 1, 4, 5});
      newhi = b.CreateShuffleVector(values, {2, 3, 6, 7});
      result = b.CreateShuffleVector(newlo, newhi, {0, 4, 2, 6});
    }
    auto store_pair = [&](Value *value, EeField low, EeField high) {
      auto *v = b.CreateBitCast(value, wide);
      set_field(low, b.CreateExtractElement(v, b.getInt32(0)));
      set_field(high, b.CreateExtractElement(v, b.getInt32(1)));
    };
    store_pair(newlo, detail::lo0, detail::lo1);
    store_pair(newhi, detail::hi0, detail::hi1);
    if (args[0].index)
      b.CreateStore(b.CreateBitCast(result, i128),
                    register_field(args[0].index));
    return true;
  }
  bool state_mmi(const ir::GuestInstruction &instruction,
                 const Control &control) {
    const auto op = instruction.opcode;
    const auto &args = instruction.operands;
    switch (op) {
    case O::MFSA:
      put_low64(args[0].index, b.CreateZExt(get_field(detail::sa), i64));
      return true;
    case O::MTSA:
      set_field(detail::sa, b.CreateAnd(low(args[0].index, i32), n32(15)));
      return true;
    case O::MTSAB:
    case O::MTSAH: {
      auto *value =
          b.CreateAnd(b.CreateXor(low(args[0].index, i32), n32(args[1].value)),
                      n32(op == O::MTSAB ? 15 : 7));
      set_field(detail::sa,
                op == O::MTSAB ? value : b.CreateShl(value, n32(1)));
      return true;
    }
    case O::PMFHI:
    case O::PMFLO:
    case O::PMTHI:
    case O::PMTLO:
    case O::PMTHL_LW:
    case O::PMFHL_LW:
    case O::PMFHL_UW:
    case O::PMFHL_SLW:
    case O::PMFHL_LH:
    case O::PMFHL_SH:
      break;
    default:
      return false;
    }
    access_guard(instruction, control, 2, 2, "mmi_accumulator_move");
    auto *words = llvm::FixedVectorType::get(i32, 4);
    auto *wide = llvm::FixedVectorType::get(i64, 2);
    auto pair = [&](EeField low, EeField high) {
      return b.CreateBitCast(
          b.CreateOr(b.CreateZExt(get_field(low), i128),
                     b.CreateShl(b.CreateZExt(get_field(high), i128), 64)),
          words);
    };
    auto *lo = pair(detail::lo0, detail::lo1);
    auto *hi = pair(detail::hi0, detail::hi1);
    auto store_pair = [&](Value *value, EeField low, EeField high) {
      auto *v = b.CreateBitCast(value, wide);
      set_field(low, b.CreateExtractElement(v, b.getInt32(0)));
      set_field(high, b.CreateExtractElement(v, b.getInt32(1)));
    };
    if (op == O::PMTHI || op == O::PMTLO || op == O::PMTHL_LW) {
      auto *source = b.CreateBitCast(get(args[0].index), words);
      if (op == O::PMTHI)
        store_pair(source, detail::hi0, detail::hi1);
      else if (op == O::PMTLO)
        store_pair(source, detail::lo0, detail::lo1);
      else {
        store_pair(b.CreateShuffleVector(lo, source, {4, 1, 6, 3}), detail::lo0,
                   detail::lo1);
        store_pair(b.CreateShuffleVector(hi, source, {5, 1, 7, 3}), detail::hi0,
                   detail::hi1);
      }
      return true;
    }
    if (!args[0].index)
      return true;
    Value *result = nullptr;
    if (op == O::PMFHI || op == O::PMFLO)
      result = op == O::PMFHI ? hi : lo;
    else if (op == O::PMFHL_LW || op == O::PMFHL_UW)
      result = op == O::PMFHL_LW ? b.CreateShuffleVector(lo, hi, {0, 4, 2, 6})
                                 : b.CreateShuffleVector(lo, hi, {1, 5, 3, 7});
    else {
      auto clamp = [&](Value *value, llvm::Type *type, std::int64_t min,
                       std::int64_t max) -> Value * {
        auto splat = [&](std::int64_t v) {
          return llvm::ConstantVector::getSplat(
              llvm::cast<llvm::VectorType>(type)->getElementCount(),
              llvm::ConstantInt::get(type->getScalarType(), v, true));
        };
        value = b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                                 &module, llvm::Intrinsic::smax, {type}),
                             {value, splat(min)});
        return b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                                &module, llvm::Intrinsic::smin, {type}),
                            {value, splat(max)});
      };
      if (op == O::PMFHL_SLW) {
        auto *value = b.CreateOr(
            b.CreateZExt(b.CreateShuffleVector(lo, {0, 2}), wide),
            b.CreateShl(b.CreateZExt(b.CreateShuffleVector(hi, {0, 2}), wide),
                        32));
        result = clamp(value, wide, INT32_MIN, INT32_MAX);
      } else {
        Value *value = b.CreateShuffleVector(lo, hi, {0, 1, 4, 5, 2, 3, 6, 7});
        if (op == O::PMFHL_SH)
          value = clamp(value, value->getType(), INT16_MIN, INT16_MAX);
        result =
            b.CreateTrunc(value, llvm::FixedVectorType::get(b.getInt16Ty(), 8));
      }
    }
    b.CreateStore(b.CreateBitCast(result, i128), register_field(args[0].index));
    return true;
  }
  bool packed_mmi(const ir::GuestInstruction &instruction) {
    // The opcode and register operands are already decoded/validated. Generate
    // portable LLVM vectors, keeping r0, source capture and full B128 writes.
    // Runtime access/fetch/quota and source admission remain outside this
    // method.
    const auto op = instruction.opcode;
    const auto &args = instruction.operands;
    unsigned bits = 0, mode = 0;
    switch (op) {
#define LANES(B, S)                                                            \
  case O::PADD##S:                                                             \
    bits = B;                                                                  \
    mode = 1;                                                                  \
    break;                                                                     \
  case O::PSUB##S:                                                             \
    bits = B;                                                                  \
    mode = 2;                                                                  \
    break;                                                                     \
  case O::PCGT##S:                                                             \
    bits = B;                                                                  \
    mode = 3;                                                                  \
    break;                                                                     \
  case O::PCEQ##S:                                                             \
    bits = B;                                                                  \
    mode = 4;                                                                  \
    break;                                                                     \
  case O::PADDS##S:                                                            \
    bits = B;                                                                  \
    mode = 5;                                                                  \
    break;                                                                     \
  case O::PSUBS##S:                                                            \
    bits = B;                                                                  \
    mode = 6;                                                                  \
    break;                                                                     \
  case O::PADDU##S:                                                            \
    bits = B;                                                                  \
    mode = 7;                                                                  \
    break;                                                                     \
  case O::PSUBU##S:                                                            \
    bits = B;                                                                  \
    mode = 8;                                                                  \
    break;                                                                     \
  case O::PEXTL##S:                                                            \
    bits = B;                                                                  \
    mode = 9;                                                                  \
    break;                                                                     \
  case O::PEXTU##S:                                                            \
    bits = B;                                                                  \
    mode = 10;                                                                 \
    break;                                                                     \
  case O::PPAC##S:                                                             \
    bits = B;                                                                  \
    mode = 11;                                                                 \
    break;
      LANES(8, B)
      LANES(16, H)
      LANES(32, W)
#undef LANES
    case O::PMAXH:
      bits = 16;
      mode = 12;
      break;
    case O::PMAXW:
      bits = 32;
      mode = 12;
      break;
    case O::PMINH:
      bits = 16;
      mode = 13;
      break;
    case O::PMINW:
      bits = 32;
      mode = 13;
      break;
    case O::PABSH:
      bits = 16;
      mode = 14;
      break;
    case O::PABSW:
      bits = 32;
      mode = 14;
      break;
    case O::PADSBH:
      bits = 16;
      mode = 15;
      break;
    case O::PSLLH:
      bits = 16;
      mode = 16;
      break;
    case O::PSLLW:
      bits = 32;
      mode = 16;
      break;
    case O::PSRLH:
      bits = 16;
      mode = 17;
      break;
    case O::PSRLW:
      bits = 32;
      mode = 17;
      break;
    case O::PSRAH:
      bits = 16;
      mode = 18;
      break;
    case O::PSRAW:
      bits = 32;
      mode = 18;
      break;
    case O::PEXEH:
    case O::PREVH:
    case O::PEXCH:
    case O::PCPYH:
      bits = 16;
      mode = 19;
      break;
    case O::PEXEW:
    case O::PEXCW:
    case O::PROT3W:
      bits = 32;
      mode = 19;
      break;
    case O::PINTH:
    case O::PINTEH:
      bits = 16;
      mode = 20;
      break;
    case O::PCPYLD:
    case O::PCPYUD:
      bits = 64;
      mode = 21;
      break;
    case O::POR:
    case O::PAND:
    case O::PXOR:
    case O::PNOR:
      bits = 64;
      mode = 22;
      break;
    case O::PEXT5:
    case O::PPAC5:
      bits = 32;
      mode = 23;
      break;
    case O::QFSRV:
      bits = 128;
      mode = 24;
      break;
    case O::PSLLVW:
    case O::PSRLVW:
    case O::PSRAVW:
      bits = 32;
      mode = 25;
      break;
    default:
      return false;
    }
    if (!args[0].index)
      return true; // None of these writes accumulators/flags.
    auto *type = llvm::FixedVectorType::get(
        llvm::IntegerType::get(context, bits), 128 / bits);
    auto *a = b.CreateBitCast(get(args[1].index), type);
    auto *v = b.CreateBitCast(get(args[2].index), type);
    auto splat = [&](std::uint64_t value) -> llvm::Value * {
      return llvm::ConstantVector::getSplat(
          type->getElementCount(),
          llvm::ConstantInt::get(type->getElementType(), value));
    };
    auto intrinsic = [&](llvm::Intrinsic::ID id,
                         llvm::ArrayRef<Value *> values) {
      return b.CreateCall(
          llvm::Intrinsic::getOrInsertDeclaration(&module, id, {type}), values);
    };
    llvm::Value *result = nullptr;
    switch (mode) {
    case 1:
      result = b.CreateAdd(a, v);
      break;
    case 2:
      result = b.CreateSub(a, v);
      break;
    case 3:
      result = b.CreateSExt(b.CreateICmpSGT(a, v), type);
      break;
    case 4:
      result = b.CreateSExt(b.CreateICmpEQ(a, v), type);
      break;
    case 5:
      result = intrinsic(llvm::Intrinsic::sadd_sat, {a, v});
      break;
    case 6:
      result = intrinsic(llvm::Intrinsic::ssub_sat, {a, v});
      break;
    case 7:
      result = intrinsic(llvm::Intrinsic::uadd_sat, {a, v});
      break;
    case 8:
      result = intrinsic(llvm::Intrinsic::usub_sat, {a, v});
      break;
    case 9:
    case 10:
    case 11: {
      const int lanes = 128 / bits, half = lanes / 2;
      llvm::SmallVector<int, 16> mask;
      for (int i = 0; i < lanes; ++i)
        mask.push_back(mode == 11 ? (i < half ? i * 2 : lanes + (i - half) * 2)
                                  : (i / 2 + (mode == 10 ? half : 0) +
                                     (i % 2 ? lanes : 0)));
      result = b.CreateShuffleVector(v, a, mask);
      break;
    }
    case 12:
      result = intrinsic(llvm::Intrinsic::smax, {a, v});
      break;
    case 13:
      result = intrinsic(llvm::Intrinsic::smin, {a, v});
      break;
    case 14: {
      auto *neg = b.CreateNeg(a);
      auto *abs = b.CreateSelect(b.CreateICmpSLT(a, splat(0)), neg, a);
      // GS/EE signed-absolute saturates INT_MIN to INT_MAX.
      result = b.CreateSelect(
          b.CreateICmpEQ(a, splat(std::uint64_t(1) << (bits - 1))),
          splat((std::uint64_t(1) << (bits - 1)) - 1), abs);
      break;
    }
    case 15: {
      llvm::SmallVector<llvm::Constant *, 8> lower;
      for (unsigned i = 0; i < 8; ++i)
        lower.push_back(b.getInt1(i < 4));
      result = b.CreateSelect(llvm::ConstantVector::get(lower),
                              b.CreateSub(a, v), b.CreateAdd(a, v));
      break;
    }
    case 16:
      result = b.CreateShl(a, splat(args[2].value & (bits - 1)));
      break;
    case 17:
      result = b.CreateLShr(a, splat(args[2].value & (bits - 1)));
      break;
    case 18:
      result = b.CreateAShr(a, splat(args[2].value & (bits - 1)));
      break;
    case 19: {
      llvm::SmallVector<int, 8> mask;
      for (unsigned i = 0; i < 128 / bits; ++i) {
        const unsigned local = i % 4, base = i - local;
        const unsigned index =
            op == O::PREVH    ? 3 - local
            : op == O::PCPYH  ? 0
            : op == O::PROT3W ? (local < 3 ? (local + 1) % 3 : 3)
            : op == O::PEXEH || op == O::PEXEW ? (local == 0   ? 2
                                                  : local == 2 ? 0
                                                               : local)
                                               : (local == 1   ? 2
                                                  : local == 2 ? 1
                                                               : local);
        mask.push_back(base + index);
      }
      result = b.CreateShuffleVector(a, mask);
      break;
    }
    case 20: {
      llvm::SmallVector<int, 8> mask;
      for (unsigned i = 0; i < 4; ++i) {
        mask.push_back(op == O::PINTH ? i : i * 2);
        mask.push_back(8 + (op == O::PINTH ? i + 4 : i * 2));
      }
      result = b.CreateShuffleVector(v, a, mask);
      break;
    }
    case 21:
      result = op == O::PCPYLD ? b.CreateShuffleVector(v, a, {0, 2})
                               : b.CreateShuffleVector(a, v, {1, 3});
      break;
    case 22:
      result = op == O::POR    ? b.CreateOr(a, v)
               : op == O::PAND ? b.CreateAnd(a, v)
               : op == O::PXOR ? b.CreateXor(a, v)
                               : b.CreateNot(b.CreateOr(a, v));
      break;
    case 23: {
      result = splat(0);
      const unsigned masks[] = {31, 0x3e0, 0x7c00, 0x8000},
                     shifts[] = {3, 6, 9, 16};
      for (unsigned i = 0; i < 4; ++i)
        result = b.CreateOr(
            result,
            op == O::PEXT5
                ? b.CreateShl(b.CreateAnd(a, splat(masks[i])), splat(shifts[i]))
                : b.CreateAnd(b.CreateLShr(a, splat(shifts[i])),
                              splat(masks[i])));
      break;
    }
    case 24: {
      auto *shift = b.CreateZExt(
          b.CreateShl(b.CreateAnd(get_field(detail::sa), n32(15)), n32(3)),
          i128);
      result = b.CreateCall(
          llvm::Intrinsic::getOrInsertDeclaration(
              &module, llvm::Intrinsic::fshr, {i128}),
          {b.CreateBitCast(a, i128), b.CreateBitCast(v, i128), shift});
      break;
    }
    case 25: {
      auto *values = b.CreateShuffleVector(a, {0, 2});
      auto *shifts = b.CreateAnd(b.CreateShuffleVector(v, {0, 2}),
                                 b.CreateShuffleVector(splat(31), {0, 2}));
      auto *value = op == O::PSLLVW   ? b.CreateShl(values, shifts)
                    : op == O::PSRLVW ? b.CreateLShr(values, shifts)
                                      : b.CreateAShr(values, shifts);
      result = b.CreateSExt(value, llvm::FixedVectorType::get(i64, 2));
      break;
    }
    default:
      llvm_unreachable("MMI lowering mode");
    }
    b.CreateStore(b.CreateBitCast(result, i128), register_field(args[0].index));
    return true;
  }
  void operation(const ir::GuestInstruction &instruction,
                 const Control &control = {}) {
    if (ps2::ee_is_cop1(instruction.opcode)) {
      cop1(instruction, control);
      return;
    }
    if (instruction.opcode == O::SYNC_L || instruction.opcode == O::SYNC_P)
      return;
    if (merge_memory(instruction.opcode)) {
      const auto op = instruction.opcode;
      const auto &a = instruction.operands;
      const bool word =
          op == O::LWL || op == O::LWR || op == O::SWL || op == O::SWR;
      const bool load =
          op == O::LWL || op == O::LWR || op == O::LDL || op == O::LDR;
      const bool left =
          op == O::LWL || op == O::SWL || op == O::LDL || op == O::SDL;
      auto *address = b.CreateAdd(low(a[1].index, i64), n64(a[2].value));
      position(guest_pc(instruction.guest_pc), control);
      auto *status = helper_call("reemotion_stub_guest_merge_static_v1",
                                 {instance, mapping_table(), mapping_count(),
                                  state, n32(word ? 4 : 8), n32(left),
                                  n32(load), n32(a[0].index), address});
      auto *done = BasicBlock::Create(context, "merge_completed", function);
      auto *failed = BasicBlock::Create(context, "merge_not_started", function);
      b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
      b.SetInsertPoint(failed);
      publish_context();
      b.CreateRet(helper_call("reemotion_stub_memory_status_v1", {status}));
      b.SetInsertPoint(done);
      return;
    }
    if (cop0_helper(instruction.opcode)) {
      const auto &a = instruction.operands;
      auto *status = helper_call(
          "reemotion_stub_cop0_v1",
          {instance, state, n32(static_cast<uint32_t>(instruction.opcode)),
           n32(instruction.opcode == O::CACHE ? a[0].value : a[0].index),
           n32(a[1].index), guest_pc(instruction.guest_pc)});
      auto *done = BasicBlock::Create(context, "cop0_completed", function);
      auto *failed = BasicBlock::Create(context, "cop0_not_started", function);
      b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
      b.SetInsertPoint(failed);
      position(guest_pc(instruction.guest_pc), control);
      publish_context();
      b.CreateRet(status);
      b.SetInsertPoint(done);
      if (phase < mapping.steps.size() &&
          mapping.steps[phase].pc == instruction.guest_pc &&
          mapping.steps[phase].opcode ==
              static_cast<uint32_t>(instruction.opcode))
        ++phase;
      return;
    }
    if (multiply_mmi(instruction, control))
      return;
    if (state_mmi(instruction, control))
      return;
    if (packed_mmi(instruction))
      return;
    if (instruction.opcode == O::ADDI) {
      const auto &a = instruction.operands;
      auto *sum =
          b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                           &module, llvm::Intrinsic::sadd_with_overflow, {i32}),
                       {low(a[1].index, i32), n32(a[2].value)});
      auto *failed = BasicBlock::Create(context, "integer_overflow", function);
      auto *done = BasicBlock::Create(context, "integer_completed", function);
      b.CreateCondBr(b.CreateExtractValue(sum, 1), failed, done);
      b.SetInsertPoint(failed);
      position(guest_pc(instruction.guest_pc), control);
      publish_context();
      b.CreateRet(n32(2));
      b.SetInsertPoint(done);
      put_low64(a[0].index, b.CreateSExt(b.CreateExtractValue(sum, 0), i64));
      return;
    }
    if (integer_helper(instruction.opcode)) {
      const auto &a = instruction.operands;
      auto *status = helper_call(
          "reemotion_stub_integer_v1",
          {state, n32(static_cast<uint32_t>(instruction.opcode)),
           n32(a[0].index), n32(a[1].index), n32(a[2].index),
           n64(ps2::ee_mmi_info(instruction.opcode) &&
                       ps2::ee_mmi_info(instruction.opcode)->schema ==
                           ps2::EeMmiSchema::simm
                   ? a[1].value
               : ps2::ee_is_trap(instruction.opcode) &&
                       instruction.operand_count == 2
                   ? a[1].value
                   : a[2].value)});
      if (const auto *mmi = ps2::ee_mmi_info(instruction.opcode)) {
        const uint32_t writes =
            (mmi->effects & 1) && a[0].index ? uint32_t(1) << a[0].index : 0;
        llvm::cast<llvm::CallInst>(status)->setMetadata(
            "reemotion.gpr.effects", llvm::MDNode::get(context, {md(writes)}));
      }
      if (ps2::ee_is_checked_arithmetic(instruction.opcode) ||
          ps2::ee_is_trap(instruction.opcode))
        llvm::cast<llvm::CallInst>(status)->setMetadata(
            "reemotion.gpr.effects",
            llvm::MDNode::get(context, {md(ps2::ee_is_checked_arithmetic(
                                               instruction.opcode) &&
                                                   a[0].index
                                               ? uint32_t(1) << a[0].index
                                               : 0)}));
      auto *done = BasicBlock::Create(context, "integer_completed", function);
      auto *failed =
          BasicBlock::Create(context, "integer_not_started", function);
      b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
      b.SetInsertPoint(failed);
      position(guest_pc(instruction.guest_pc), control);
      publish_context();
      b.CreateRet(status);
      b.SetInsertPoint(done);
      return;
    }
    if (instruction.opcode == O::CFC2 || instruction.opcode == O::CTC2 ||
        instruction.opcode == O::VCALLMS || instruction.opcode == O::QMFC2 ||
        instruction.opcode == O::QMTC2 || instruction.opcode == O::LQC2 ||
        instruction.opcode == O::SQC2 || instruction.opcode == O::VCALLMSR ||
        ps2::ee_is_vu_macro(instruction.opcode)) {
      cop2(instruction, control);
      return;
    }
    const auto &a = instruction.operands;
    const unsigned dest = a[0].index;
    Value *result = nullptr;
    switch (instruction.opcode) {
    case O::LUI:
      result =
          b.CreateSExt(n32(static_cast<std::uint32_t>(a[1].value << 16)), i64);
      break;
    case O::ADDIU:
      // The word operation wraps in i32, then sign-extends into low64. Leave
      // nsw/nuw unset: guest wrapping is valid even when host signed arithmetic
      // would overflow, and the register's high64 is preserved separately.
      result =
          b.CreateSExt(b.CreateAdd(low(a[1].index, i32),
                                   n32(static_cast<std::uint32_t>(a[2].value))),
                       i64);
      break;
    case O::DADDIU:
      // B64 modulo addition consumes the sign-extended immediate; scalar
      // writeback preserves the unrelated high64 of the raw GPR.
      result = b.CreateAdd(low(a[1].index, i64), n64(a[2].value));
      break;
    case O::DSLL:
      result = b.CreateShl(low(a[1].index, i64), n64(a[2].value));
      break;
    case O::ORI:
      result = b.CreateOr(low(a[1].index, i64), n64(a[2].value));
      break;
    case O::ANDI:
      result = b.CreateAnd(low(a[1].index, i64), n64(a[2].value));
      break;
    case O::ADDU:
      result = b.CreateSExt(
          b.CreateAdd(low(a[1].index, i32), low(a[2].index, i32)), i64);
      break;
    case O::SUBU:
      result = b.CreateSExt(
          b.CreateSub(low(a[1].index, i32), low(a[2].index, i32)), i64);
      break;
    case O::XOR:
      result = b.CreateXor(low(a[1].index, i64), low(a[2].index, i64));
      break;
    case O::SLTU:
      result = b.CreateZExt(
          b.CreateICmpULT(low(a[1].index, i64), low(a[2].index, i64)), i64);
      break;
    case O::SRL:
      result =
          b.CreateSExt(b.CreateLShr(low(a[1].index, i32),
                                    n32(static_cast<uint32_t>(a[2].value))),
                       i64);
      break;
    case O::DSLL32:
      result = b.CreateShl(low(a[1].index, i64), n64(a[2].value + 32));
      break;
    case O::DSRL32:
      result = b.CreateLShr(low(a[1].index, i64), n64(a[2].value + 32));
      break;
    case O::OR:
      result = b.CreateOr(low(a[1].index, i64), low(a[2].index, i64));
      break;
    case O::SLL:
      result =
          b.CreateSExt(b.CreateShl(low(a[1].index, i32),
                                   n32(static_cast<std::uint32_t>(a[2].value))),
                       i64);
      break;
    case O::AND:
      result = b.CreateAnd(low(a[1].index, i64), low(a[2].index, i64));
      break;
    case O::XORI:
      result = b.CreateXor(low(a[1].index, i64), n64(a[2].value));
      break;
    case O::NOR:
      result =
          b.CreateNot(b.CreateOr(low(a[1].index, i64), low(a[2].index, i64)));
      break;
    case O::DADDU:
      result = b.CreateAdd(low(a[1].index, i64), low(a[2].index, i64));
      break;
    case O::DSUBU:
      result = b.CreateSub(low(a[1].index, i64), low(a[2].index, i64));
      break;
    case O::SLT:
      result = b.CreateZExt(
          b.CreateICmpSLT(low(a[1].index, i64), low(a[2].index, i64)), i64);
      break;
    case O::SLTI:
    case O::SLTIU:
      result = b.CreateZExt(
          instruction.opcode == O::SLTI
              ? b.CreateICmpSLT(low(a[1].index, i64), n64(a[2].value))
              : b.CreateICmpULT(low(a[1].index, i64), n64(a[2].value)),
          i64);
      break;
    case O::MOVZ:
    case O::MOVN: {
      auto *condition = b.CreateICmpEQ(low(a[2].index, i64), n64(0));
      if (instruction.opcode == O::MOVN)
        condition = b.CreateNot(condition);
      result = b.CreateSelect(condition, low(a[1].index, i64), low(dest, i64));
      break;
    }
    case O::SRA:
      result = b.CreateSExt(b.CreateAShr(low(a[1].index, i32), n32(a[2].value)),
                            i64);
      break;
    case O::SLLV:
    case O::SRLV:
    case O::SRAV: {
      auto *amount = b.CreateAnd(low(a[2].index, i32), n32(31));
      auto *value = low(a[1].index, i32);
      result = b.CreateSExt(
          instruction.opcode == O::SLLV   ? b.CreateShl(value, amount)
          : instruction.opcode == O::SRLV ? b.CreateLShr(value, amount)
                                          : b.CreateAShr(value, amount),
          i64);
      break;
    }
    case O::DSRL:
    case O::DSRA:
    case O::DSRA32: {
      auto *amount =
          n64(a[2].value + (instruction.opcode == O::DSRA32 ? 32 : 0));
      result = instruction.opcode == O::DSRL
                   ? b.CreateLShr(low(a[1].index, i64), amount)
                   : b.CreateAShr(low(a[1].index, i64), amount);
      break;
    }
    case O::DSLLV:
    case O::DSRLV:
    case O::DSRAV: {
      auto *amount = b.CreateAnd(low(a[2].index, i64), n64(63));
      auto *value = low(a[1].index, i64);
      result = instruction.opcode == O::DSLLV   ? b.CreateShl(value, amount)
               : instruction.opcode == O::DSRLV ? b.CreateLShr(value, amount)
                                                : b.CreateAShr(value, amount);
      break;
    }
    case O::LBU:
    case O::LH:
    case O::LHU:
    case O::LWU:
    case O::LQ:
    case O::SQ:
    case O::SH:
    case O::LB:
    case O::LW:
    case O::SB:
    case O::LD:
    case O::SD:
    case O::SW:
      memory(instruction, control);
      return;
    case O::SYSCALL:
      syscall(instruction, control);
      return;
    default:
      llvm_unreachable("Prevalidated non-control opcode");
    }
    put_low64(dest, result);
  }
  void code_marker(const ir::GuestInstruction &instruction,
                   llvm::ArrayRef<uint32_t> words) {
    auto *data = llvm::ConstantDataArray::get(context, words);
    auto *expected = new llvm::GlobalVariable(
        module, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data,
        "reemotion_code_block_m" + std::to_string(source.id));
    expected->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    code_blocks.emplace_back(expected, code_words.size());
    code_words.append(words.begin(), words.end());
    const Control control{};
    auto *ptr = b.getPtrTy();
    auto marker = module.getOrInsertFunction(
        "reemotion_marker_code_v1",
        llvm::FunctionType::get(
            i32, {ptr, ptr, ptr, ptr, i32, i32, i32, i32, i64}, false));
    auto *call = b.CreateCall(
        marker, {instance, state, shared_state, expected, n32(words.size()),
                 guest_pc(instruction.guest_pc),
                 n32(control.target ? (control.indirect ? 7 : 3) : 0),
                 branch_pc(control), control.target ? control.target : n64(0)});
    llvm::SmallVector<llvm::Metadata *, 8> prefix;
    for (auto *i : committed_prefix)
      prefix.push_back(
          llvm::MDNode::get(context, {md(static_cast<uint32_t>(i->opcode)),
                                      md(i->cost_key), md(i->guest_pc)}));
    call->setMetadata("reemotion.code.prefix",
                      llvm::MDNode::get(context, prefix));
    // A page proof may avoid source comparison only for a complete, fixed
    // single-stage physical range. Refuse every intersecting overlap or split;
    // the ordinary word-by-word guard keeps first-match mapping semantics.
    uint32_t bank = 0, offset = 0;
    if (!source.image.relocatable && mapping.stages.size() == 1) {
      const uint64_t begin = instruction.guest_pc;
      const uint64_t end = begin + words.size() * 4;
      bool unique = true;
      for (const auto &r : mapping.stages[0].ranges) {
        const uint64_t range_end = uint64_t(r.address) + r.length;
        if (begin >= range_end || r.address >= end)
          continue;
        if (bank || begin < r.address || end > range_end ||
            (r.bank != 1 && r.bank != 2) || !(r.flags & 1)) {
          unique = false;
          break;
        }
        const uint64_t physical = uint64_t(r.offset) + begin - r.address;
        const uint64_t bytes = words.size() * 4;
        const uint64_t size =
            r.bank == 1 ? REEMOTION_STUB_RAM_BYTES : REEMOTION_STUB_SPR_BYTES;
        if (physical > size || bytes > size - physical) {
          unique = false;
          break;
        }
        bank = r.bank;
        offset = uint32_t(physical);
      }
      if (!unique)
        bank = offset = 0;
    }
    call->setMetadata("reemotion.code.physical",
                      llvm::MDNode::get(context, {md(bank), md(offset)}));
    // A successful source check preserves the local register bank. Mismatch
    // publication exits this path; it cannot feed a later syscall selector.
    call->setMetadata("reemotion.gpr.effects",
                      llvm::MDNode::get(context, {md(0)}));
  }
  void plain(const ir::GuestInstruction &instruction,
             const Control &control = {}) {
    if (!control.target) {
      ++atom;
      atom_pc = instruction.guest_pc;
      atom_weight = 1;
    }
    fetch_guard(guest_pc64(instruction.guest_pc), control);
    operation(instruction, control);
    if (instruction.opcode != O::SYSCALL)
      committed_prefix.push_back(&instruction);
  }
  void emit_transfer(const ir::GuestInstruction &instruction) {
    // Capture inputs first, install any link, then execute the slot. The slot
    // may overwrite a tested register or JR source without changing this jump.
    ++atom;
    atom_pc = instruction.guest_pc;
    atom_weight = 2;
    const auto pc = instruction.guest_pc;
    fetch_guard(guest_pc64(pc));
    const auto op = instruction.opcode;
    const bool indirect_jump = op == O::JR || op == O::JALR;
    const bool direct_jump = op == O::J || op == O::JAL;
    const bool dynamic_jump =
        indirect_jump || (source.image.relocatable && direct_jump);
    Value *condition = nullptr, *captured = nullptr;
    std::uint32_t direct = 0;
    if (indirect_jump)
      captured = low(instruction.operands[op == O::JR ? 0 : 1].index, i64);
    else {
      direct = static_cast<std::uint32_t>(
          instruction.operands[instruction.operand_count - 1].value);
      if (!direct_jump && ps2::ee_is_cop1(op)) {
        cop1_guard(instruction, {});
        auto *flag = b.CreateICmpNE(
            b.CreateAnd(get_field(detail::fcsr), n32(1U << 23)), n32(0));
        condition = op == O::BC1T || op == O::BC1TL ? flag : b.CreateNot(flag);
      } else if (op == O::BC0F || op == O::BC0T || op == O::BC0FL ||
                 op == O::BC0TL) {
        llvm::IRBuilder<> entry_builder(&function->getEntryBlock(),
                                        function->getEntryBlock().begin());
        auto *sample =
            entry_builder.CreateAlloca(i32, nullptr, "dma_condition");
        auto *status = helper_call("reemotion_stub_bc0_v1", {instance, sample});
        auto *done = BasicBlock::Create(context, "bc0_sampled", function);
        auto *failed = BasicBlock::Create(context, "bc0_not_started", function);
        b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
        b.SetInsertPoint(failed);
        position(guest_pc(pc), {});
        publish_context();
        b.CreateRet(status);
        b.SetInsertPoint(done);
        condition =
            b.CreateICmpEQ(b.CreateLoad(i32, sample),
                           n32((op == O::BC0T || op == O::BC0TL) ? 1 : 0));
      } else if (!direct_jump) {
        auto *lhs = low(instruction.operands[0].index, i64);
        if (op == O::BEQ || op == O::BNE || op == O::BEQL || op == O::BNEL) {
          auto *rhs = low(instruction.operands[1].index, i64);
          condition = op == O::BEQ || op == O::BEQL ? b.CreateICmpEQ(lhs, rhs)
                                                    : b.CreateICmpNE(lhs, rhs);
        } else if (op == O::BLTZ || op == O::BLTZL || op == O::BLTZAL ||
                   op == O::BLTZALL)
          condition = b.CreateICmpSLT(lhs, n64(0));
        else if (op == O::BGEZ || op == O::BGEZL || op == O::BGEZAL ||
                 op == O::BGEZALL)
          condition = b.CreateICmpSGE(lhs, n64(0));
        else if (op == O::BGTZ || op == O::BGTZL)
          condition = b.CreateICmpSGT(lhs, n64(0));
        else
          condition = b.CreateICmpSLE(lhs, n64(0));
      }
      if (source.image.relocatable && direct_jump) {
        auto *region = b.CreateAnd(guest_pc(pc + 4U), n32(0xf0000000U));
        captured = b.CreateZExt(
            b.CreateOr(region,
                       n32((instruction.source_encoding & 0x03ffffffU) << 2)),
            i64);
      } else {
        captured =
            condition ? b.CreateZExt(b.CreateSelect(condition, guest_pc(direct),
                                                    guest_pc(pc + 8U)),
                                     i64)
                      : guest_pc64(direct);
      }
    }
    if (op == O::JAL || op == O::JALR || ps2::ee_is_link_branch(op))
      put_low64(op == O::JALR ? instruction.operands[0].index : 31,
                b.CreateSExt(guest_pc(pc + 8U), i64));
    committed_prefix.push_back(&instruction);
    if (ps2::ee_annuls_delay_slot(op)) {
      // Fork before the slot so the untaken likely path cannot inherit its
      // memory/device effects. Condition capture still precedes slot writes.
      auto *taken = BasicBlock::Create(context, "taken_likely", function);
      auto *annulled = BasicBlock::Create(context, "annulled_slot", function);
      b.CreateCondBr(condition, taken, annulled);
      const auto branch_cost = committed_prefix;
      b.SetInsertPoint(annulled);
      flush_cost(guest_pc(pc + 8U));
      b.CreateBr(target(pc + 8U));
      b.SetInsertPoint(taken);
      committed_prefix = branch_cost;
    }
    plain(*instructions.lookup(pc + 4U), {pc, captured, indirect_jump});
    flush_cost(b.CreateTrunc(captured, i32), {},
               indirect_jump ? captured : nullptr);
    if (intc_wait_address) {
      auto *waiting = BasicBlock::Create(context, "poll_waiting", function);
      auto *resumed = BasicBlock::Create(context, "poll_resumed", function);
      b.CreateCondBr(condition, waiting, resumed);
      b.SetInsertPoint(waiting);
      auto number = [&](unsigned i) {
        return llvm::mdconst::extract<llvm::ConstantInt>(
                   wait_loop->getOperand(i))
            ->getZExtValue();
      };
      if (number(0) != 1 && number(0) != 4) {
        // Revalidate the complete skipped source, including the other CFG
        // block, before admitting more virtual iterations. Device effects in
        // the wait may dirty it; the next ordinary block entry checks again.
        llvm::SmallVector<uint32_t, 32> expected;
        for (auto pc = number(2); pc <= number(1) + 4; pc += 4)
          expected.push_back(instructions.lookup(pc)->source_encoding);
        code_marker(*instructions.lookup(number(2)), expected);
        intc_wait_address = b.CreateAdd(low(number(3), i64), n64(number(4)));
      }
      auto *status =
          number(0) == 1 ? helper_call("reemotion_stub_intc_wait_v1",
                                       {instance, intc_wait_address,
                                        b.CreateZExt(condition, i32)})
          : number(0) == 4
              ? helper_call("reemotion_stub_gs_wait_v1",
                            {instance, intc_wait_address,
                             b.CreateZExt(condition, i32), n64(number(5))})
          : number(0) == 3
              ? helper_call("reemotion_stub_command_wait_v1",
                            {instance, state, intc_wait_address,
                             b.CreateZExt(condition, i32), n32(number(5)),
                             n32(number(6)), n32(number(7)), n64(number(8))})
              : helper_call("reemotion_stub_poll_wait_v1",
                            {instance, state, intc_wait_address,
                             b.CreateZExt(condition, i32), n32(number(5)),
                             n32(number(6)), n32(number(7)), n64(number(8)),
                             low(number(10), i64), low(number(11), i64)});
      auto *done = BasicBlock::Create(context, "intc_wait_complete", function);
      auto *failed = BasicBlock::Create(context, "intc_wait_failed", function);
      b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), done, failed);
      b.SetInsertPoint(failed);
      position(b.CreateTrunc(captured, i32));
      copy_context();
      b.CreateRet(status);
      b.SetInsertPoint(done);
      b.CreateBr(resumed);
      b.SetInsertPoint(resumed);
    }
    if (dynamic_jump)
      indirect(captured, op == O::JR && instruction.operands[0].index == 31
                             ? pc
                             : UINT32_MAX);
    else if (condition && !ps2::ee_annuls_delay_slot(op))
      b.CreateCondBr(condition, target(direct), target(pc + 8U));
    else
      b.CreateBr(target(direct));
  }
  void bitstream_fusion(std::uint32_t pc) {
    auto found = bitstream_refills.find(pc);
    if (found == bitstream_refills.end() || phase >= mapping.stages.size())
      return;
    const auto *record = found->second.first;
    auto number = [&](unsigned n) {
      return llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(n))
          ->getZExtValue();
    };
    const auto head = static_cast<std::uint32_t>(number(0));
    auto ranges = mapping.stages[phase].ranges;
    std::sort(ranges.begin(), ranges.end(), [](const auto &a, const auto &b) {
      return a.address < b.address;
    });
    bool ram = false;
    std::optional<std::uint32_t> source_offset;
    std::uint64_t end = 0;
    for (const auto &r : ranges) {
      if (!r.length || r.address < end)
        return;
      end = std::uint64_t(r.address) + r.length;
      ram |= r.address == 0 && r.length == REEMOTION_STUB_RAM_BYTES &&
             r.bank == 1 && r.offset == 0 && (r.flags & 6) == 6;
      if (head >= r.address && std::uint64_t(head) + 152 <= end &&
          r.bank == 1 && (r.flags & 1) &&
          std::uint64_t(r.offset) + head - r.address + 152 <=
              REEMOTION_STUB_RAM_BYTES)
        source_offset = r.offset + head - r.address;
    }
    if (!ram || !source_offset)
      return;
    bool callbacks = false;
    for (const auto name :
         {"reemotion.thread.entries", "reemotion.overlay.thread.entries"})
      if (auto *entries = module.getNamedMetadata(name))
        for (auto *entry : entries->operands())
          callbacks |=
              llvm::mdconst::extract<llvm::ConstantInt>(entry->getOperand(1))
                  ->equalsInt(3);
    llvm::SmallVector<llvm::Constant *, 30> values;
    for (unsigned n = 1; n <= 8; ++n)
      values.push_back(n64(number(n)));
    values.push_back(n64(*source_offset));
    values.push_back(n64(head));
    values.push_back(n64(callbacks));
    for (unsigned k = 0; k < detail::bitstream_refill_words.size(); k += 2)
      values.push_back(
          n64(uint64_t(detail::bitstream_refill_words[k]) |
              (uint64_t(detail::bitstream_refill_words[k + 1]) << 32)));
    auto *data = llvm::ConstantArray::get(
        llvm::ArrayType::get(i64, values.size()), values);
    auto *descriptor = new llvm::GlobalVariable(
        module, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data,
        "reemotion_mapping_m" + std::to_string(source.id) + "_bitstream_" +
            std::to_string(head) + "_s" + std::to_string(phase));
    descriptor->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    descriptor->setAlignment(llvm::Align(8));
    auto *status = helper_call(
        "reemotion_stub_bitstream_refill_v1",
        {state, instance, shared_state, descriptor, n32(found->second.second),
         module.getFunction(callbacks ? "reemotion_stub_quota_events_v1"
                                      : "reemotion_stub_quota_point_v1")});
    auto *literal = BasicBlock::Create(context, "bitstream.literal", function);
    auto *done = BasicBlock::Create(context, "bitstream.done", function);
    auto *terminal =
        BasicBlock::Create(context, "bitstream.terminal", function);
    auto *choice = b.CreateSwitch(status, terminal, 9);
    choice->addCase(n32(0), literal);
    choice->addCase(n32(1), done);
    for (const unsigned offset : {36, 48, 100, 108, 124, 132, 144})
      choice->addCase(n32(((offset + 1) << 8) | 2), target(head + offset));
    b.SetInsertPoint(terminal);
    b.CreateRet(b.CreateLShr(status, n32(8)));
    b.SetInsertPoint(done);
    indirect(low(31, i64), head + 144);
    b.SetInsertPoint(literal);
  }
  void emit_region(std::uint64_t start) {
    // Preserve source metadata for packaging, while letting LLVM see
    // whole straight-line regions without a native entry/store for every PC.
    b.SetInsertPoint(blocks.lookup(start));
    phase = start >> 32;
    committed_prefix.clear();
    auto pc = static_cast<std::uint32_t>(start);
    // Guest CFG blocks, not partitioned native regions, own source validity.
    // A running block may finish after a write; every entry/backedge rechecks.
    llvm::SmallVector<uint32_t, 16> words;
    for (auto cursor = pc;; cursor += 4U) {
      const auto &i = *instructions.lookup(cursor);
      words.push_back(i.source_encoding);
      if (transfer(i.opcode)) {
        words.push_back(instructions.lookup(cursor + 4U)->source_encoding);
        break;
      }
      if ((phase < mapping.steps.size() && mapping.steps[phase].pc == cursor &&
           mapping.steps[phase].opcode == static_cast<uint32_t>(i.opcode)) ||
          !instructions.contains(cursor + 4U) || leaders.contains(cursor + 4U))
        break;
    }
    ++atom;
    atom_pc = pc;
    atom_weight = 1;
    code_marker(*instructions.lookup(pc), words);
    if (std::find(profiling_points.begin(), profiling_points.end(), pc) !=
        profiling_points.end()) {
      // Keep the selected source boundary through inlining/CFG merging.
      // The post-optimization profiling Pass replaces this diagnostic-only
      // marker with timestamp imports; no guest cost or operation is added.
      auto *point = b.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
          &module, llvm::Intrinsic::sideeffect));
      point->setMetadata(
          "reemotion.profile.point",
          llvm::MDNode::get(context, {md(source.id, 64), md(pc)}));
    }
    bitstream_fusion(pc);
    intc_wait_address = nullptr;
    wait_loop = nullptr;
    const auto edge = pc + (words.size() - 2) * 4;
    if (words.size() >= 2) {
      auto found = wait_loops.find(edge);
      if (found != wait_loops.end()) {
        wait_loop = found->second;
        auto number = [&](unsigned i) {
          return llvm::mdconst::extract<llvm::ConstantInt>(
                     wait_loop->getOperand(i))
              ->getZExtValue();
        };
        // A foreign entry in the middle of the body must not authorize a
        // wait without its literal read. Lowering knows the final leader set,
        // including discovered entry/return targets unavailable to the Pass.
        const bool unbounded = number(0) == 1 || number(0) == 4;
        if (pc == number(unbounded ? 2 : 9))
          intc_wait_address =
              unbounded ? b.CreateAdd(low(number(3), i64), n64(number(4)))
                        : n64(0);
      }
    }
    for (;;) {
      const auto &instruction = *instructions.lookup(pc);
      if (transfer(instruction.opcode)) {
        emit_transfer(instruction);
        return;
      }
      const auto old_phase = phase;
      plain(instruction);
      pc += 4U;
      if (old_phase != phase || !instructions.contains(pc) ||
          leaders.contains(pc)) {
        flush_cost(guest_pc(pc));
        b.CreateBr(target(pc));
        return;
      }
    }
  }
  llvm::Metadata *md(std::uint64_t value, unsigned width = 32) {
    return llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(context, llvm::APInt(width, value)));
  }
  void metadata() {
    // Initialization bytes are package data, not a mapped guest address. Later
    // the package Pass materializes its independent startup description.
    const auto suffix = std::to_string(source.id);
    // Packaging facts own their integer values, independently of globals that
    // InstCombine/GlobalDCE may fold away after helper specialization.
    llvm::SmallVector<llvm::Metadata *, 8> stages, steps;
    for (const auto &s : mapping.stages) {
      llvm::SmallVector<llvm::Metadata *, 8> ranges;
      for (const auto &r : s.ranges)
        ranges.push_back(llvm::MDNode::get(
            context, {md(r.address), md(r.length), md(r.offset), md(r.bank),
                      md(r.flags), md(r.cache), md(r.owner)}));
      stages.push_back(llvm::MDNode::get(context, ranges));
    }
    for (const auto &s : mapping.steps)
      steps.push_back(llvm::MDNode::get(
          context, {md(s.pc), md(s.opcode), md(s.index), md(s.mask), md(s.hi),
                    md(s.lo0), md(s.lo1), md(s.next_stage)}));
    module.getOrInsertNamedMetadata("reemotion.mapping")
        ->addOperand(llvm::MDNode::get(
            context, {md(mapping.profile), llvm::MDNode::get(context, stages),
                      llvm::MDNode::get(context, steps)}));
    auto *image = llvm::ConstantDataArray::get(
        context, llvm::ArrayRef(reinterpret_cast<const std::uint8_t *>(
                                    source.image.bytes.data()),
                                source.image.bytes.size()));
    new llvm::GlobalVariable(module, image->getType(), true,
                             llvm::GlobalValue::ExternalLinkage, image,
                             "reemotion_image_m" + suffix);
    auto *regions = module.getOrInsertNamedMetadata("reemotion.regions");
    for (const auto &r : source.image.regions)
      regions->addOperand(llvm::MDNode::get(
          context,
          {md(r.guest_start), md(r.memory_size), md(r.byte_count), md(r.flags),
           md(r.image_offset, 64), md(r.alignment), md(r.physical_address),
           md(static_cast<unsigned>(r.installation))}));
    llvm::SmallVector<llvm::Metadata *, 8> module_metadata{
        md(source.id),
        md(source.entry_pc),
        md(static_cast<unsigned>(precision)),
        md(source.timing_profile_id),
        md(source.image.id, 64),
        llvm::MDString::get(
            context, "transitional-lowering-v6; native-signature17; "
                     "machine-layout5; "
                     "context-free-mmio-v1; entry-clone; static-mapping-v1; "
                     "memory-view-layout3; discovered-thread-entries; "
                     "ee-weighted-fp8-policy2")};
    if (source.image.elf_hash || source.image.runtime_capture ||
        source.image.relocatable) {
      module_metadata.push_back(
          md(source.image.elf_hash ? source.image.elf_hash->low64 : 0, 64));
      module_metadata.push_back(
          md(source.image.elf_hash ? source.image.elf_hash->high64 : 0, 64));
      module_metadata.push_back(md((source.image.elf_hash ? 2 : 0) |
                                   (source.image.runtime_capture ? 1 : 0) |
                                   (source.image.relocatable ? 4 : 0)));
    }
    module.getOrInsertNamedMetadata("reemotion.module")
        ->addOperand(llvm::MDNode::get(context, module_metadata));
    module.getOrInsertNamedMetadata("reemotion.numeric")
        ->addOperand(llvm::MDNode::get(
            context,
            {md(1), md(static_cast<unsigned>(precision)),
             llvm::MDString::get(context, ps2::cop1_profile_name(precision))}));
    module.getOrInsertNamedMetadata("reemotion.native_entries")
        ->addOperand(
            llvm::MDNode::get(context, {md(source.entry_pc),
                                        llvm::ValueAsMetadata::get(function)}));
    auto *dependencies =
        module.getOrInsertNamedMetadata("reemotion.dependencies");
    for (const auto &span : source.source_spans)
      dependencies->addOperand(llvm::MDNode::get(
          context, {md(span.guest_start), md(span.byte_count),
                    md(span.image_offset, 64), md(span.digest)}));
    module.getOrInsertNamedMetadata("reemotion.features")
        ->addOperand(
            llvm::MDNode::get(context, md(source.required_features, 64)));
    auto *facts = module.getOrInsertNamedMetadata("reemotion.thread.facts");
    for (const auto &instruction : source.instructions) {
      llvm::SmallVector<llvm::Metadata *, 8> values{
          md(instruction.guest_pc),
          md(static_cast<uint32_t>(instruction.opcode))};
      for (const auto &operand : instruction.operands)
        values.push_back(llvm::MDNode::get(
            context, {md(operand.index), md(operand.value, 64),
                      md(static_cast<unsigned>(operand.kind)),
                      md(static_cast<unsigned>(operand.bank))}));
      values.push_back(md(instruction.operand_count));
      facts->addOperand(llvm::MDNode::get(context, values));
    }
    auto *records = module.getOrInsertNamedMetadata("reemotion.instructions");
    for (const auto &instruction : source.instructions)
      records->addOperand(llvm::MDNode::get(
          context,
          {md(instruction.guest_pc),
           md(static_cast<std::uint32_t>(instruction.opcode)),
           md(instruction.source_encoding, 64), md(instruction.cost_key)}));
  }

public:
  Lowerer(const ir::Module &input, llvm::LLVMContext &c, detail::EeStub &stub,
          ps2::Cop1Precision selected, const runtime::StaticMappingPlan &plan,
          std::optional<LoweringError> &diagnostic, bool specialize_memory,
          bool coverage, std::span<const std::uint32_t> profile_points)
      : source(input), mapping(plan), access_coverage(coverage),
        profiling_points(profile_points), context(c), module(*stub.module),
        b(c, llvm::ConstantFolder{},
          llvm::IRBuilderCallbackInserter([this](llvm::Instruction *i) {
            i->setMetadata(
                "reemotion.atom",
                llvm::MDNode::get(
                    context, {md(atom, 64), md(atom_weight), md(atom_pc)}));
          })),
        i32(b.getInt32Ty()), i64(b.getInt64Ty()), i128(b.getInt128Ty()),
        context_type(stub.context_type) {
    precision = selected;
    auto *range_type = llvm::StructType::getTypeByName(
        context, "struct.ReEmotionMappingRangeV1");
    for (std::size_t stage = 0; stage < mapping.stages.size(); ++stage) {
      llvm::SmallVector<llvm::Constant *, 8> rows;
      for (const auto &r : mapping.stages[stage].ranges)
        rows.push_back(llvm::ConstantStruct::get(
            range_type,
            {n32(r.address), n32(r.length), n32(r.offset), n32(r.bank),
             n32(r.flags), n32(r.cache), n32(r.owner)}));
      auto *array = llvm::ConstantArray::get(
          llvm::ArrayType::get(range_type, rows.size()), rows);
      auto *global = new llvm::GlobalVariable(
          module, array->getType(), true, llvm::GlobalValue::PrivateLinkage,
          array,
          "reemotion_mapping_m" + std::to_string(source.id) + "_s" +
              std::to_string(stage));
      global->setAlignment(llvm::Align(4));
      mapping_tables.push_back(global);
    }
    numeric_type = stub.numeric_type;
    numeric_helper = stub.cop1[static_cast<unsigned>(selected) - 1];
    // These seed entry points belong to separately generated VU blocks, not
    // the EE module's public API. Let DCE remove unused SIMD/pipeline helpers.
    for (const auto name :
         {"reemotion_vu_pair_v7", "reemotion_vu_state_valid_v7"})
      module.getFunction(name)->setLinkage(llvm::GlobalValue::InternalLinkage);
    for (auto *helper : stub.cop1)
      helper->setLinkage(llvm::GlobalValue::InternalLinkage);
    const bool has_syscall =
        std::any_of(source.instructions.begin(), source.instructions.end(),
                    [](const auto &instruction) {
                      return instruction.opcode == O::SYSCALL;
                    });
    function = stub.entry;
    if (source.image.relocatable) {
      stub.entry->setLinkage(llvm::GlobalValue::InternalLinkage);
      function = llvm::Function::Create(
          llvm::FunctionType::get(
              i32, {b.getPtrTy(), b.getPtrTy(), b.getPtrTy()}, false),
          llvm::GlobalValue::ExternalLinkage, "relative_entry", module);
    }
    function->deleteBody();
    // Seed attributes describe Clang's retaining body, not generated guest
    // code. Rebuild supported attributes without inferring readonly/noalias for
    // Runtime calls or allowing fast-math to weaken the chosen numeric profile.
    function->setAttributes(llvm::AttributeList{});
    function->setName("reemotion_lowered_m" + std::to_string(source.id));
    function->addFnAttr(llvm::Attribute::StrictFP);
    instance = function->getArg(0);
    instance->setName("machine");
    function->addParamAttr(
        0, llvm::Attribute::getWithAlignment(context, llvm::Align(16)));
    shared_state = function->getArg(1);
    shared_state->setName("shared_context");
    read = module.getFunction("reemotion_stub_guest_read_static_v1");
    write = module.getFunction("reemotion_stub_guest_write_static_v1");
    if (specialize_memory)
      for (std::size_t stage = 0; stage < mapping.stages.size(); ++stage) {
        auto [r, w] = detail::specialize_static_memory(
            module, mapping.stages[stage].ranges,
            "m" + std::to_string(source.id) + "_s" + std::to_string(stage));
        mapping_reads.push_back(r);
        mapping_writes.push_back(w);
      }
    stub.read->setLinkage(llvm::GlobalValue::InternalLinkage);
    stub.write->setLinkage(llvm::GlobalValue::InternalLinkage);
    sync = stub.sync;
    reply_type = stub.reply_type;
    for (auto &helper : module)
      if (&helper != function && !helper.isDeclaration())
        helper.setLinkage(llvm::GlobalValue::InternalLinkage);
    stub.clone->setLinkage(llvm::GlobalValue::InternalLinkage);
    stub.sync->setLinkage(llvm::GlobalValue::InternalLinkage);
    // Bounded backwards-edge intervals are grouping hints, not execution
    // shortcuts. They remain valid across LLVM's shared dispatch/recovery CFG.
    llvm::SmallVector<llvm::Metadata *, 16> loops;
    for (const auto &i : source.instructions) {
      if (!transfer(i.opcode) || i.opcode == O::JR || i.opcode == O::JALR ||
          i.opcode == O::JAL || ps2::ee_is_link_branch(i.opcode))
        continue;
      auto destination = i.operands[i.operand_count - 1].value;
      if (destination <= i.guest_pc &&
          std::uint64_t(i.guest_pc) + 8 <= UINT32_MAX)
        loops.push_back(
            llvm::MDNode::get(context, {md(destination), md(i.guest_pc + 8)}));
    }
    function->setMetadata("reemotion.loop.intervals",
                          llvm::MDNode::get(context, loops));
    // Emit owned facts first. The mandatory LLVM Pass discovers legal thread
    // roots before region construction; no source IR is passed to that Pass.
    metadata();
    detail::run_ee_bitstream_pass(module);
    if (specialize_memory && !access_coverage && !source.image.relocatable)
      for (auto *record :
           module.getNamedMetadata("reemotion.bitstream.refills")->operands()) {
        auto head =
            llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(0))
                ->getZExtValue();
        bitstream_refills.try_emplace(head, record, 0);
        bitstream_refills.try_emplace(head + 48, record, 1);
      }
    detail::run_ee_wait_loop_pass(module);
    for (auto *record :
         module.getNamedMetadata("reemotion.wait.loops")->operands())
      wait_loops.try_emplace(
          llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(1))
              ->getZExtValue(),
          record);
    if (specialize_memory && !access_coverage) {
      detail::run_ee_return_target_pass(module);
      for (auto *row :
           module.getNamedMetadata("reemotion.return.targets")->operands()) {
        auto n = [&](unsigned at) {
          return llvm::mdconst::extract<llvm::ConstantInt>(row->getOperand(at))
              ->getZExtValue();
        };
        auto &hints = return_hints[n(0)];
        for (unsigned at = 1; at < row->getNumOperands(); ++at)
          hints.push_back(n(at));
      }
    }
    detail::run_ee_indirect_target_pass(module);
    for (auto *record :
         module.getNamedMetadata("reemotion.indirect.targets")->operands())
      return_sites.insert(
          llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(0))
              ->getZExtValue());
    auto discovered = detail::run_ee_thread_pass(module);
    if (!discovered) {
      diagnostic = discovered.error();
      return;
    }
    std::set<uint32_t> thread_entries;
    for (auto *record :
         module.getNamedMetadata("reemotion.thread.entries")->operands()) {
      auto value = [&](unsigned i) {
        return llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(i))
            ->getZExtValue();
      };
      const uint32_t pc = value(0);
      if (value(1) == 1 || value(1) == 3)
        thread_entries.insert(pc);
      else
        return_sites.insert(pc);
    }
    // Resume entries are actual CFG leaders, not arbitrary guest PCs. Each
    // image owns its own table even when another image uses the same addresses.
    for (const auto &block : source.blocks)
      thread_entries.insert(block.first_guest_pc);
    for (const auto &instruction : source.instructions) {
      if (!transfer(instruction.opcode))
        continue;
      const auto op = instruction.opcode;
      if (op != O::JR && op != O::JALR &&
          !(source.image.relocatable && (op == O::J || op == O::JAL)))
        thread_entries.insert(static_cast<uint32_t>(
            instruction.operands[instruction.operand_count - 1].value));
      if (op != O::JR && op != O::J)
        thread_entries.insert(instruction.guest_pc + 8U);
    }
    llvm::DenseMap<uint64_t, const ir::GuestInstruction *> code_by_pc;
    code_by_pc.reserve(source.instructions.size());
    for (const auto &i : source.instructions)
      code_by_pc.try_emplace(i.guest_pc, &i);
    for (auto it = thread_entries.begin(); it != thread_entries.end();)
      if (!code_by_pc.contains(*it))
        it = thread_entries.erase(it);
      else
        ++it;
    auto *catalogue = module.getOrInsertNamedMetadata("reemotion.ee.package");
    for (auto start : thread_entries) {
      std::string bytes;
      uint32_t pc = start;
      for (;;) {
        auto *found = code_by_pc.lookup(pc);
        if (!found)
          break;
        for (unsigned j = 0; j < 4; ++j)
          bytes.push_back(found->source_encoding >> (8 * j));
        const bool branch = transfer(found->opcode);
        pc += 4U;
        if (branch) {
          auto *slot = code_by_pc.lookup(pc);
          if (slot)
            for (unsigned j = 0; j < 4; ++j)
              bytes.push_back(slot->source_encoding >> (8 * j));
          break;
        }
        if (thread_entries.contains(pc))
          break;
      }
      if (source.image.relocatable)
        bytes.assign(reinterpret_cast<const char *>(source.image.bytes.data()),
                     source.image.bytes.size());
      for (uint32_t stage = 0; stage < mapping.stages.size(); ++stage)
        catalogue->addOperand(llvm::MDNode::get(
            context, {md(source.id), md(start), md(stage),
                      llvm::MDString::get(context, function->getName()),
                      llvm::MDString::get(context, bytes),
                      md(source.image.relocatable ? 1 : 0)}));
    }
    std::set<std::pair<std::uint32_t, std::uint32_t>> admitted_entries{
        {source.entry_pc, 0}};
    for (auto pc : thread_entries)
      for (uint32_t stage = 0; stage < mapping.stages.size(); ++stage)
        admitted_entries.emplace(pc, stage);
    llvm::SmallVector<llvm::Constant *, 8> entry_words;
    for (auto [pc, stage] : admitted_entries) {
      entry_words.push_back(n32(pc));
      entry_words.push_back(n32(stage));
    }
    auto *entry_data = llvm::ConstantArray::get(
        llvm::ArrayType::get(i32, entry_words.size()), entry_words);
    auto *entry_table = new llvm::GlobalVariable(
        module, entry_data->getType(), true, llvm::GlobalValue::PrivateLinkage,
        entry_data,
        "reemotion_mapping_m" + std::to_string(source.id) + "_thread_entries");
    auto *entry = BasicBlock::Create(context, "entry", function);
    b.SetInsertPoint(entry);
    llvm::IRBuilder<> allocations(entry, entry->begin());
    auto *local = allocations.CreateAlloca(context_type, nullptr, "context");
    local->setAlignment(llvm::Align(64));
    state = local;
    vu_reply = allocations.CreateAlloca(
        llvm::StructType::getTypeByName(context, "struct.ReEmotionVuReplyV1"),
        nullptr, "vu_reply");
    vu_reply->setAlignment(llvm::Align(8));
    vu_read = allocations.CreateAlloca(i32, nullptr, "vu_read");
    read_bits = allocations.CreateAlloca(i128, nullptr, "read_bits");
    if (specialize_memory && !access_coverage)
      memory_binding = allocations.CreateAlloca(
          detail::memory_binding_type(context), nullptr, "memory_binding");
    numeric_result =
        allocations.CreateAlloca(numeric_type, nullptr, "cop1_result");
    if (has_syscall) {
      service_reply =
          allocations.CreateAlloca(reply_type, nullptr, "service_reply");
      service_reply->setAlignment(llvm::Align(16));
    }
    Value *status;
    if (source.image.relocatable) {
      status = helper_call("reemotion_stub_relative_entry_v1",
                           {instance, shared_state, state, function->getArg(2),
                            entry_table, n32(entry_words.size() / 2),
                            n32(source.image.bytes.size()), n32(has_syscall)});
    } else {
      status =
          helper_call("reemotion_stub_entry_v1",
                      {instance, shared_state, state,
                       thread_entries.empty()
                           ? n32(source.entry_pc)
                           : helper_call("reemotion_stub_entry_pc_v1",
                                         {instance, shared_state, entry_table,
                                          n32(entry_words.size() / 2)}),
                       n32(has_syscall)});
    }
    auto *supported = BasicBlock::Create(context, "normal_entry", function);
    auto *failed = BasicBlock::Create(context, "entry_rejected", function);
    b.CreateCondBr(b.CreateICmpEQ(status, n32(0)), supported, failed);
    b.SetInsertPoint(failed);
    b.CreateRet(status);
    b.SetInsertPoint(supported);
    if (source.image.relocatable)
      guest_base =
          helper_call("reemotion_stub_relative_base_v1", {function->getArg(2)});
    machine = b.CreateLoad(instance->getType(),
                           b.CreateStructGEP(stub.machine_type, instance, 0),
                           "memory_view");
    auto *mapping_status = helper_call(
        "reemotion_stub_mapping_guard_v1",
        {machine, n64(runtime::mapping_identity(mapping)),
         thread_entries.empty()
             ? n32(0)
             : helper_call("reemotion_stub_entry_stage_v1", {machine})});
    auto *mapping_ok = BasicBlock::Create(context, "mapping_valid", function);
    auto *mapping_failed =
        BasicBlock::Create(context, "mapping_rejected", function);
    b.CreateCondBr(b.CreateICmpEQ(mapping_status, n32(0)), mapping_ok,
                   mapping_failed);
    b.SetInsertPoint(mapping_failed);
    b.CreateRet(mapping_status);
    b.SetInsertPoint(mapping_ok);
    if (memory_binding) {
      auto *binding_type = detail::memory_binding_type(context);
      auto load = [&](Value *owner, unsigned offset, llvm::Type *type) {
        auto *value = b.CreateLoad(
            type, b.CreateConstGEP1_64(b.getInt8Ty(), owner, offset));
        value->setMetadata("reemotion.host.control",
                           llvm::MDNode::get(context, {}));
        return value;
      };
      auto *ram =
          load(machine, offsetof(ReEmotionMemoryViewV1, ram), b.getPtrTy());
      auto *spr = load(machine, offsetof(ReEmotionMemoryViewV1, scratchpad),
                       b.getPtrTy());
      auto *cop0 =
          load(instance, offsetof(ReEmotionMachineV1, cop0), b.getPtrTy());
      auto *readable = b.CreateICmpEQ(
          load(machine, offsetof(ReEmotionMemoryViewV1, reserved), i32),
          n32(0));
      auto *count =
          load(machine, offsetof(ReEmotionMemoryViewV1, protected_count), i32);
      auto *ranges =
          load(machine, offsetof(ReEmotionMemoryViewV1, protected_ranges),
               b.getPtrTy());
      auto *writable =
          b.CreateAnd(readable, b.CreateOr(b.CreateICmpEQ(count, n32(0)),
                                           b.CreateIsNotNull(ranges)));
      const std::array<Value *, 5> fields{ram, spr, cop0, readable, writable};
      for (unsigned i = 0; i < fields.size(); ++i)
        b.CreateStore(fields[i],
                      b.CreateStructGEP(binding_type, memory_binding, i))
            ->setMetadata("reemotion.host.control",
                          llvm::MDNode::get(context, {}));
    }
    instructions.reserve(source.instructions.size());
    blocks.reserve(source.instructions.size());
    leaders.reserve(source.instructions.size());
    indirect_dispatchers.reserve(mapping.stages.size());
    leaders.insert(source.entry_pc);
    // Split native regions at guest edges and known call continuations, without
    // adding arbitrary-PC entries.
    for (const auto &instruction : source.instructions) {
      instructions.try_emplace(instruction.guest_pc, &instruction);
      const auto op = instruction.opcode;
      if (!transfer(op))
        continue;
      if (op != O::JR && op != O::JALR &&
          !(source.image.relocatable && (op == O::J || op == O::JAL)))
        leaders.insert(static_cast<std::uint32_t>(
            instruction.operands[instruction.operand_count - 1].value));
      if (op != O::JR && op != O::J)
        leaders.insert(instruction.guest_pc + 8U);
      if (op == O::JAL || op == O::JALR || ps2::ee_is_link_branch(op))
        return_sites.insert(instruction.guest_pc + 8U);
    }
    for (auto it = return_sites.begin(); it != return_sites.end();) {
      if (!instructions.contains(*it))
        it = return_sites.erase(it);
      else
        ++it;
    }
    leaders.insert(thread_entries.begin(), thread_entries.end());
    leaders.insert(return_sites.begin(), return_sites.end());
    for (const auto pc : profiling_points) {
      const auto *previous = pc >= 4 ? instructions.lookup(pc - 4) : nullptr;
      if (instructions.contains(pc) &&
          (!leaders.contains(pc) || (previous && transfer(previous->opcode)))) {
        diagnostic = LoweringError{
            LoweringErrorKind::invalid_ir, pc,
            "Profiling point is not an ordinary guest block entry"};
        return;
      }
    }
    if (thread_entries.empty())
      b.CreateBr(target(source.entry_pc));
    else {
      auto *selected_pc = get_field(detail::pc);
      if (source.image.relocatable)
        selected_pc = b.CreateSub(selected_pc, guest_base);
      auto *selected_stage =
          helper_call("reemotion_stub_entry_stage_v1", {machine});
      auto *key =
          b.CreateOr(b.CreateZExt(selected_pc, i64),
                     b.CreateShl(b.CreateZExt(selected_stage, i64), n64(32)));
      auto *invalid =
          BasicBlock::Create(context, "thread_entry_missing", function);
      auto *dispatch = b.CreateSwitch(key, invalid, entry_words.size() / 2);
      for (unsigned i = 0; i < entry_words.size(); i += 2) {
        const auto pc =
            static_cast<llvm::ConstantInt *>(entry_words[i])->getZExtValue();
        phase = static_cast<llvm::ConstantInt *>(entry_words[i + 1])
                    ->getZExtValue();
        dispatch->addCase(n64((uint64_t(phase) << 32) | pc), target(pc));
      }
      b.SetInsertPoint(invalid);
      copy_context();
      b.CreateRet(n32(1));
    }
    for (std::size_t i = 0; i < pending.size(); ++i)
      emit_region(pending[i]);
    // One owned pool avoids one ELF section/symbol per basic block and gives
    // ThinLTO's prevailing data unit a bounded set of retained globals.
    auto *data = llvm::ConstantDataArray::get(context, code_words);
    auto *pool = new llvm::GlobalVariable(
        module, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data,
        "reemotion_code_block_m" + std::to_string(source.id) + "_words");
    pool->setSection(".rodata.reemotion.code");
    for (auto [block, offset] : code_blocks) {
      llvm::Constant *indices[] = {n32(0), n32(offset)};
      auto *pointer = llvm::ConstantExpr::getInBoundsGetElementPtr(
          data->getType(), pool, indices);
      block->replaceAllUsesWith(pointer);
      block->eraseFromParent();
    }
  }
};
} // namespace
const char *lowering_error_name(LoweringErrorKind kind) noexcept {
  switch (kind) {
  case LoweringErrorKind::invalid_ir:
    return "invalid_ir";
  case LoweringErrorKind::unsupported:
    return "unsupported";
  case LoweringErrorKind::target:
    return "target";
  case LoweringErrorKind::llvm_verification:
    return "llvm_verification";
  case LoweringErrorKind::stub_module:
    return "stub_module";
  }
  return "unknown";
}
Result<std::unique_ptr<llvm::Module>, LoweringError>
detail::lower_ee_raw(const ir::Module &input, llvm::LLVMContext &context,
                     const LoweringOptions &options,
                     const ir::ProfileBindings &bindings,
                     const runtime::StaticMappingPlan *mapping_override) {
  // All construction lives in a fresh LLVMContext and private parsed template.
  // Repeated or concurrent calls cannot retain mutated types/functions from a
  // previous module, and no build-time tools are invoked by this API.
  const auto verified = ir::verify_module(input, bindings);
  const auto profile = options.fp_profile.value_or(
      static_cast<ps2::Cop1Precision>(input.semantic_profile_id));
  if (!ps2::cop1_profile_name(profile) || input.timing_profile_id != 1)
    return failure(LoweringError{LoweringErrorKind::unsupported, 0,
                                 "Unknown numeric/timing execution profile"});
  if (!verified)
    return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                 verified.error().message});
  if (input.image.relocatable && !mapping_override)
    return failure(
        LoweringError{LoweringErrorKind::unsupported, input.entry_pc,
                      "Relative EE source requires an owning startup mapping"});
  if ((input.required_features & ir::installed_source_feature))
    return failure(LoweringError{
        LoweringErrorKind::unsupported, 0,
        "Guest-installed source activation is not supported by this backend"});
  for (const auto &instruction : input.instructions) {
    const auto op = instruction.opcode;
    // Reject unsupported lowering before constructing a partial function.
    // Frontend acceptance alone cannot authorize a generic native operation.
    if (op != O::LUI && op != O::ADDIU && op != O::ORI && op != O::LW &&
        op != O::ANDI && op != O::BEQ && op != O::SLL && op != O::SB &&
        op != O::LB && op != O::BNE && op != O::JR && op != O::OR &&
        op != O::JAL && op != O::SYSCALL && op != O::ADDU && op != O::SUBU &&
        op != O::XOR && op != O::SLTU && op != O::SRL && op != O::DSLL32 &&
        op != O::DSRL32 && op != O::LD && op != O::SD && op != O::SW &&
        op != O::SYNC_L && op != O::SYNC_P && op != O::CTC2 && op != O::CFC2 &&
        op != O::VCALLMS && op != O::QMFC2 && op != O::QMTC2 && op != O::LQC2 &&
        op != O::SQC2 && op != O::VCALLMSR && op != O::DADDIU &&
        op != O::DSLL && !cop0_helper(op) && !integer_helper(op) &&
        !scalar_extension(op) && !merge_memory(op) && !transfer(op) &&
        !ps2::ee_is_vu_macro(op) && !ps2::ee_is_cop1(op))
      return failure(LoweringError{
          LoweringErrorKind::unsupported, instruction.guest_pc,
          "Opcode is outside the implemented LLVM lowering subset"});
  }
  if (!input.has_entry || input.instructions.empty())
    return failure(
        LoweringError{LoweringErrorKind::unsupported, 0,
                      "Lowering requires an executable module with an entry"});
  if (options.optimization != LlvmOptimization::none &&
      options.optimization != LlvmOptimization::ssa &&
      options.optimization != LlvmOptimization::o2 &&
      options.optimization != LlvmOptimization::o3)
    return failure(LoweringError{LoweringErrorKind::unsupported, 0,
                                 "Unknown LLVM optimization mode"});
  if (options.profiling_helpers &&
      (!options.profiling || options.profiling_accesses ||
       !options.profiling_points.empty()))
    return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                 "Invalid profiling helper selection"});
  if (!options.profiling_points.empty() &&
      (!options.profiling || options.profiling_accesses ||
       options.profiling_points.size() > 4096 ||
       std::any_of(options.profiling_points.begin(),
                   options.profiling_points.end(),
                   [](auto pc) { return pc & 3; })))
    return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                 "Invalid profiling point selection"});
  llvm::DenseMap<std::uint64_t, const ir::GuestInstruction *> instructions;
  instructions.reserve(input.instructions.size());
  for (const auto &instruction : input.instructions)
    instructions.try_emplace(instruction.guest_pc, &instruction);
  for (const auto &instruction : input.instructions) {
    if (!transfer(instruction.opcode))
      continue;
    const auto slot = instructions.find(instruction.guest_pc + 4U);
    // A branch owns its slot dependency even if the slot has an ordinary entry.
    // Nested transfers need control semantics this backend does not model.
    if (slot == instructions.end() || transfer(slot->second->opcode))
      return failure(LoweringError{
          LoweringErrorKind::unsupported, instruction.guest_pc + 4U,
          "A delay slot requires a canonical non-control instruction"});
  }
  auto selected_target = detail::create_host_target(options.target);
  if (!selected_target)
    return failure(selected_target.error());
  auto machine = std::move(*selected_target);
  auto stub = detail::load_ee_stub(detail::embedded_ee_stub(), context,
                                   machine->createDataLayout(),
                                   machine->getTargetTriple());
  if (!stub)
    return failure(stub.error());
  auto &module = *stub->module;
  module.setModuleIdentifier("reemotion.ps2.m" + std::to_string(input.id));
  // Rebind native and canonical output together without changing source words.
  auto selected_input = input;
  selected_input.semantic_profile_id = static_cast<unsigned>(profile);
  detail::bind_stub_fp_environment(module);
  auto mapping = ir::analyze_static_tlb(selected_input);
  if (!mapping)
    return failure(LoweringError{LoweringErrorKind::unsupported,
                                 mapping.error().guest_pc,
                                 mapping.error().message});
  if (mapping_override) {
    if (!mapping->steps.empty())
      return failure(LoweringError{
          LoweringErrorKind::unsupported, input.entry_pc,
          "Overlay images cannot reinitialize the startup TLB plan"});
    auto valid = runtime::validate_static_mapping(*mapping_override);
    if (!valid)
      return failure(LoweringError{LoweringErrorKind::invalid_ir,
                                   input.entry_pc, valid.error().message});
    *mapping = *mapping_override;
  }
  std::optional<LoweringError> thread_diagnostic;
  Lowerer lowering(selected_input, context, *stub, profile, *mapping,
                   thread_diagnostic,
                   options.optimization != LlvmOptimization::none,
                   options.profiling_accesses, options.profiling_points);
  if (thread_diagnostic)
    return failure(std::move(*thread_diagnostic));
  if (options.profiling_accesses) {
    // Call-site string attributes survive argument promotion; ordinary custom
    // metadata alone is discarded when LLVM rebuilds a call with fewer args.
    for (auto &f : *stub->module)
      for (auto &bb : f)
        for (auto &i : bb)
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
            if (auto *site = call->getMetadata("reemotion.memory.site")) {
              call->addParamAttr(
                  3, llvm::Attribute::get(context, "reemotion.memory.address"));
              if (auto *address =
                      llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(3)))
                call->addFnAttr(llvm::Attribute::get(
                    context, "reemotion.memory.constant",
                    std::to_string(address->getZExtValue())));
              for (unsigned n = 0; n < 3; ++n) {
                auto *value = llvm::mdconst::extract<llvm::ConstantInt>(
                    site->getOperand(n));
                const char *name = n == 0   ? "reemotion.memory.pc"
                                   : n == 1 ? "reemotion.memory.width"
                                            : "reemotion.memory.write";
                call->addFnAttr(llvm::Attribute::get(
                    context, name, std::to_string(value->getZExtValue())));
              }
            }
  }
  stub->entry->addFnAttr("target-cpu", detail::host_cpu(options.target));
  stub->entry->addFnAttr("target-features",
                         detail::host_features(options.target));
  return std::move(stub->module);
}
Result<std::string, LoweringError>
lower_module_to_llvm(const ir::Module &input, const LoweringOptions &options,
                     const ir::ProfileBindings &bindings,
                     std::span<const ir::Module> additional_ee) {
  llvm::LLVMContext context;
  auto raw = detail::lower_ee_raw(input, context, options, bindings);
  if (!raw)
    return failure(raw.error());
  auto added = detail::add_ee_images(**raw, input, options, additional_ee);
  if (!added)
    return failure(added.error());
  auto machine = detail::create_host_target(options.target);
  if (!machine)
    return failure(machine.error());
  auto finished = detail::finish_llvm_module(**raw, **machine, options);
  if (!finished)
    return failure(finished.error());
  std::string text;
  llvm::raw_string_ostream stream(text);
  (*finished)->print(stream, nullptr);
  return text;
}
} // namespace reemotion::aot
