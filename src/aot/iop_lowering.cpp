#include "reemotion/aot/iop_lowering.hpp"
#include "host_target.hpp"
#include "llvm_module.hpp"
#include "reemotion/ps2/irx.hpp"
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/runtime/iop_abi.h"
#include "template/ee_stub.hpp"
#include <array>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>
#include <optional>

namespace reemotion::aot {
Result<std::unique_ptr<llvm::Module>, LoweringError>
detail::lower_iop_raw(const iop::Module &source, llvm::LLVMContext &c,
                      const LoweringOptions &options) {
  auto checked = iop::verify(source);
  if (!checked)
    return failure(LoweringError{LoweringErrorKind::invalid_ir,
                                 static_cast<unsigned>(checked.error().offset),
                                 checked.error().message});
  auto target = detail::create_host_target(options.target);
  if (!target)
    return failure(target.error());
  auto parsed = detail::load_ee_stub(detail::embedded_ee_stub(), c,
                                     (*target)->createDataLayout(),
                                     (*target)->getTargetTriple());
  if (!parsed)
    return failure(parsed.error());
  auto m = std::move(parsed->module);
  auto *i32 = llvm::Type::getInt32Ty(c);
  auto *ptr = llvm::PointerType::getUnqual(c);
  auto *state = llvm::StructType::getTypeByName(c, "struct.ReEmotionIopCpuV1");
  auto *machine =
      llvm::StructType::getTypeByName(c, "struct.ReEmotionIopMachineV1");
  auto *step = m->getFunction("reemotion_iop_execute_v1");
  auto *compiled = m->getFunction("reemotion_iop_compiled_v1");
  auto *valid = m->getFunction("reemotion_iop_native_state_valid_v1");
  auto *relocate = m->getFunction("reemotion_iop_relocated_word_v1");
  if (!state || !machine || !step || !compiled || !valid || !relocate ||
      state->isOpaque() || machine->isOpaque() ||
      state->getNumElements() != 15 || machine->getNumElements() != 10 ||
      m->getDataLayout().getStructLayout(state)->getSizeInBytes() !=
          REEMOTION_IOP_CPU_BYTES ||
      m->getDataLayout().getStructLayout(machine)->getSizeInBytes() !=
          REEMOTION_IOP_MACHINE_BYTES ||
      step->getFunctionType() !=
          llvm::FunctionType::get(i32, {ptr, ptr, i32}, false) ||
      compiled->getFunctionType() !=
          llvm::FunctionType::get(i32, {ptr, ptr, i32, i32}, false) ||
      valid->getFunctionType() !=
          llvm::FunctionType::get(i32, {ptr, ptr}, false))
    return failure(LoweringError{LoweringErrorKind::stub_module, 0,
                                 "Invalid IOP native execution template"});
  const std::array<std::uint64_t, 15> cpu_offsets{
      offsetof(ReEmotionIopCpuV1, gpr),
      offsetof(ReEmotionIopCpuV1, pc),
      offsetof(ReEmotionIopCpuV1, hi),
      offsetof(ReEmotionIopCpuV1, lo),
      offsetof(ReEmotionIopCpuV1, status),
      offsetof(ReEmotionIopCpuV1, cause),
      offsetof(ReEmotionIopCpuV1, epc),
      offsetof(ReEmotionIopCpuV1, load_reg),
      offsetof(ReEmotionIopCpuV1, load_value),
      offsetof(ReEmotionIopCpuV1, load_pending),
      offsetof(ReEmotionIopCpuV1, branch_target),
      offsetof(ReEmotionIopCpuV1, branch_pc),
      offsetof(ReEmotionIopCpuV1, branch_pending),
      offsetof(ReEmotionIopCpuV1, retired),
      offsetof(ReEmotionIopCpuV1, reserved)};
  const std::array<std::uint64_t, 10> machine_offsets{
      offsetof(ReEmotionIopMachineV1, layout),
      offsetof(ReEmotionIopMachineV1, bytes),
      offsetof(ReEmotionIopMachineV1, owner),
      offsetof(ReEmotionIopMachineV1, read),
      offsetof(ReEmotionIopMachineV1, write),
      offsetof(ReEmotionIopMachineV1, module_base),
      offsetof(ReEmotionIopMachineV1, module_bytes),
      offsetof(ReEmotionIopMachineV1, remaining),
      offsetof(ReEmotionIopMachineV1, retired),
      offsetof(ReEmotionIopMachineV1, reserved)};
  auto layout_matches = [&](llvm::StructType *type, auto offsets) {
    const auto *layout = m->getDataLayout().getStructLayout(type);
    for (unsigned n = 0; n < offsets.size(); ++n)
      if (layout->getElementOffset(n) != offsets[n])
        return false;
    return true;
  };
  if (!layout_matches(state, cpu_offsets) ||
      !layout_matches(machine, machine_offsets))
    return failure(LoweringError{
        LoweringErrorKind::stub_module, 0,
        "IOP template field offsets do not match the native ABI"});
  llvm::DenseMap<std::uint64_t, iop::IrxRelocation> fixups;
  llvm::DenseSet<std::uint64_t> gates;
  llvm::DenseSet<std::uint64_t> export_data;
  // Verification proves ordered, complete executable-word coverage. Retain a
  // conservative envelope, including embedded data, imports and exports.
  const std::uint64_t source_begin = source.instructions.front().pc;
  const std::uint64_t source_end =
      std::uint64_t(source.instructions.back().pc) + 4;
  const bool continue_ram_stores = source_end <= iop::ram_bytes;
  fixups.reserve(source.instructions.size());
  gates.reserve(source.instructions.size());
  if (!source.source.empty()) {
    auto irx = iop::parse_irx(source.source);
    if (!irx)
      return failure(
          LoweringError{LoweringErrorKind::invalid_ir, 0, irx.error().message});
    std::vector<std::byte> ram(iop::ram_bytes);
    auto installed = iop::install_irx(*irx, ram, 0);
    if (!installed)
      return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                   installed.error().message});
    for (const auto &r : irx->relocations)
      fixups.insert({r.offset, r});
    for (const auto &lib : installed->imports)
      for (auto pc : lib.functions)
        gates.insert(pc);
    for (const auto &lib : installed->exports)
      for (std::uint64_t at = lib.address,
                         end = at + 20 + (lib.functions.size() + 1) * 4;
           at < end; at += 4)
        export_data.insert(at);
  }
  auto *f = llvm::Function::Create(
      llvm::FunctionType::get(i32, {ptr, ptr}, false),
      llvm::GlobalValue::ExternalLinkage,
      "reemotion_iop_m" + std::to_string(source.id) + "_native_v1", *m);
  // The shared C seed is strictfp even for its integer IOP helpers. Match it
  // as EE lowering does, otherwise LLVM rejects inlining across this edge
  // before the constant instruction word can specialize the decoder.
  f->addFnAttr(llvm::Attribute::StrictFP);
  llvm::IRBuilder<> b(llvm::BasicBlock::Create(c, "entry", f));
  auto *dispatch = llvm::BasicBlock::Create(c, "dispatch", f);
  auto *budget = llvm::BasicBlock::Create(c, "budget", f);
  auto *select = llvm::BasicBlock::Create(c, "select", f);
  auto *missing = llvm::BasicBlock::Create(c, "missing", f);
  llvm::AllocaInst *resumed_slot = nullptr;
  {
    auto *check = llvm::BasicBlock::Create(c, "check", f);
    auto *admit = llvm::BasicBlock::Create(c, "admit", f);
    auto *invalid = llvm::BasicBlock::Create(c, "invalid", f);
    resumed_slot = b.CreateAlloca(b.getInt1Ty(), nullptr, "resumed.slot");
    auto *credit = b.CreateLoad(b.getInt64Ty(),
                                b.CreateStructGEP(machine, f->getArg(0), 7));
    b.CreateCondBr(b.CreateICmpEQ(credit, b.getInt64(0)), budget, check);
    b.SetInsertPoint(check);
    b.CreateCondBr(
        b.CreateICmpNE(b.CreateCall(valid, {f->getArg(0), f->getArg(1)}),
                       b.getInt32(0)),
        admit, invalid);
    b.SetInsertPoint(invalid);
    b.CreateRet(b.getInt32(4));
    b.SetInsertPoint(admit);
    b.CreateStore(
        b.CreateICmpNE(
            b.CreateLoad(i32, b.CreateStructGEP(state, f->getArg(1), 12)),
            b.getInt32(0)),
        resumed_slot);
  }
  b.CreateBr(dispatch);
  b.SetInsertPoint(dispatch);
  auto *remaining =
      b.CreateLoad(b.getInt64Ty(), b.CreateStructGEP(machine, f->getArg(0), 7));
  b.CreateCondBr(b.CreateICmpEQ(remaining, b.getInt64(0)), budget, select);
  b.SetInsertPoint(budget);
  b.CreateRet(b.getInt32(0));
  b.SetInsertPoint(select);
  auto *base = b.CreateLoad(i32, b.CreateStructGEP(machine, f->getArg(0), 5));
  auto *pc = b.CreateLoad(i32, b.CreateStructGEP(state, f->getArg(1), 1));
  auto *sw = b.CreateSwitch(b.CreateSub(pc, base), missing,
                            source.instructions.size());
  b.SetInsertPoint(missing);
  b.CreateRet(b.getInt32(1));
  llvm::DenseMap<std::uint32_t, llvm::BasicBlock *> entries;
  llvm::DenseMap<std::uint32_t, std::uint32_t> words;
  const auto control = [](std::uint32_t word) {
    const auto op = word >> 26;
    return (op >= 1 && op <= 7) ||
           (!op && ((word & 63) == 8 || (word & 63) == 9));
  };
  for (const auto &i : source.instructions)
    words.insert({i.pc, i.word});
  for (const auto &i : source.instructions)
    if (!gates.contains(i.pc) && !export_data.contains(i.pc)) {
      auto *block =
          llvm::BasicBlock::Create(c, "pc_" + std::to_string(i.pc), f);
      entries.insert({i.pc, block});
      sw->addCase(b.getInt32(i.pc), block);
    }
  for (const auto &i : source.instructions) {
    if (gates.contains(i.pc) || export_data.contains(i.pc))
      continue;
    auto *block = entries.lookup(i.pc);
    // Entries are predeclared for forward edges. Keep each entry beside the
    // execution blocks appended below, so bounded region partitioning does
    // not separate every instruction from its own semantic body.
    if (block != &f->back())
      block->moveAfter(&f->back());
    b.SetInsertPoint(block);
    {
      // Direct continuations bypass the central switch, retaining the exact
      // existing quota boundary (including a branch's independently paid slot).
      auto *execute = llvm::BasicBlock::Create(c, "execute", f);
      auto *credit = b.CreateLoad(b.getInt64Ty(),
                                  b.CreateStructGEP(machine, f->getArg(0), 7));
      b.CreateCondBr(b.CreateICmpEQ(credit, b.getInt64(0)), budget, execute);
      b.SetInsertPoint(execute);
    }
    auto *instruction_base =
        b.CreateLoad(i32, b.CreateStructGEP(machine, f->getArg(0), 5));
    auto *entry_slot = b.CreateLoad(b.getInt1Ty(), resumed_slot);
    b.CreateStore(b.getFalse(), resumed_slot);
    auto link_success = [&]() {
      auto *next = entries.lookup(i.pc + 4U);
      // Straight-line native code continues directly. Only a real delay slot
      // or an initially resumed captured slot needs destination selection.
      const auto previous = words.find(i.pc - 4U);
      const bool slot = previous != words.end() && control(previous->second);
      const auto fixup = fixups.find(i.pc);
      const auto old_fixup = fixups.find(i.pc - 4U);
      const bool unknown =
          (fixup != fixups.end() &&
           (fixup->second.type == 2 || !(i.word >> 26))) ||
          (old_fixup != fixups.end() &&
           (old_fixup->second.type == 2 ||
            (previous != words.end() && !(previous->second >> 26))));
      if (next && !slot && !unknown) {
        auto *captured = llvm::BasicBlock::Create(c, "captured.slot", f);
        b.CreateCondBr(entry_slot, captured, next);
        b.SetInsertPoint(captured);
      }
      auto *actual =
          b.CreateLoad(i32, b.CreateStructGEP(state, f->getArg(1), 1));
      auto *current_base =
          b.CreateLoad(i32, b.CreateStructGEP(machine, f->getArg(0), 5));
      if (slot) {
        const auto op = previous->second >> 26;
        std::optional<std::uint32_t> target_pc;
        if (op == 1 || (op >= 4 && op <= 7))
          target_pc =
              i.pc +
              std::uint32_t(std::int32_t(std::int16_t(previous->second)) * 4);
        else if ((op == 2 || op == 3) && old_fixup != fixups.end() &&
                 old_fixup->second.type == 4)
          target_pc = (previous->second & 0x3ffffffu) << 2;
        if (target_pc)
          if (auto *target = entries.lookup(*target_pc);
              target && target != next) {
            auto *other = llvm::BasicBlock::Create(c, "branch.other", f);
            b.CreateCondBr(
                b.CreateICmpEQ(
                    actual, b.CreateAdd(current_base, b.getInt32(*target_pc))),
                target, other);
            b.SetInsertPoint(other);
          }
      }
      if (next)
        b.CreateCondBr(
            b.CreateICmpEQ(actual,
                           b.CreateAdd(current_base, b.getInt32(i.pc + 4U))),
            next, dispatch);
      else
        b.CreateBr(dispatch);
    };
    llvm::Value *word = b.getInt32(i.word);
    if (auto r = fixups.find(i.pc); r != fixups.end()) {
      std::uint32_t pair = 0;
      if (r->second.type == 5)
        for (const auto &region : source.regions)
          if (r->second.pair >= region.address &&
              r->second.pair - region.address <= region.initialized &&
              region.initialized - (r->second.pair - region.address) >= 4) {
            const auto at = region.offset + r->second.pair - region.address;
            for (unsigned n = 0; n < 4; ++n)
              pair |= std::to_integer<std::uint32_t>(source.image[at + n])
                      << (8 * n);
            break;
          }
      word = b.CreateCall(relocate,
                          {instruction_base, word, b.getInt32(r->second.type),
                           b.getInt32(pair)});
    }
    const auto op = i.word >> 26;
    const bool store = op == 40 || op == 41 || op == 42 || op == 43 || op == 46;
    const bool load = op >= 32 && op <= 38;
    llvm::Value *disjoint = nullptr;
    llvm::Value *ram_load = nullptr;
    const auto relocation = fixups.find(i.pc);
    if (store && continue_ram_stores &&
        (relocation == fixups.end() || relocation->second.type == 6)) {
      // Capture the same pre-load-delay address as the semantic core. A plain
      // RAM write outside this source envelope cannot invalidate its admitted
      // instructions. Other modules are checked on their next owner admission.
      auto rs = (i.word >> 21) & 31;
      llvm::Value *a = b.getInt32(0);
      if (rs)
        a = b.CreateLoad(i32, b.CreateConstGEP1_32(i32, f->getArg(1), rs));
      llvm::Value *address = b.CreateAdd(
          a, b.CreateSExt(b.CreateTrunc(word, b.getInt16Ty()), i32));
      if (op == 42 || op == 46)
        address = b.CreateAnd(address, b.getInt32(~3u));
      auto *alias =
          b.CreateAnd(b.CreateICmpUGE(address, b.getInt32(0x80000000)),
                      b.CreateICmpULT(address, b.getInt32(0xc0000000)));
      auto *physical = b.CreateZExt(
          b.CreateSelect(alias, b.CreateAnd(address, b.getInt32(0x1fffffff)),
                         address),
          b.getInt64Ty());
      const unsigned width = op == 40 ? 1 : op == 41 ? 2 : 4;
      auto *end = b.CreateAdd(physical, b.getInt64(width));
      auto *image = b.CreateZExt(instruction_base, b.getInt64Ty());
      auto *start = b.CreateAdd(image, b.getInt64(source_begin));
      auto *image_end = b.CreateAdd(image, b.getInt64(source_end));
      disjoint = b.CreateAnd(
          b.CreateAnd(b.CreateICmpULE(end, b.getInt64(iop::ram_bytes)),
                      b.CreateICmpULE(image_end, b.getInt64(iop::ram_bytes))),
          b.CreateOr(b.CreateICmpULE(end, start),
                     b.CreateICmpUGE(physical, image_end)),
          "store.outside.image");
    }
    if (load) {
      const auto rs = (i.word >> 21) & 31;
      llvm::Value *a =
          rs ? b.CreateLoad(i32, b.CreateConstGEP1_32(i32, f->getArg(1), rs))
             : static_cast<llvm::Value *>(b.getInt32(0));
      llvm::Value *address = b.CreateAdd(
          a, b.CreateSExt(b.CreateTrunc(word, b.getInt16Ty()), i32));
      if (op == 34 || op == 38)
        address = b.CreateAnd(address, b.getInt32(~3u));
      auto *alias =
          b.CreateAnd(b.CreateICmpUGE(address, b.getInt32(0x80000000)),
                      b.CreateICmpULT(address, b.getInt32(0xc0000000)));
      auto *physical = b.CreateZExt(
          b.CreateSelect(alias, b.CreateAnd(address, b.getInt32(0x1fffffff)),
                         address),
          b.getInt64Ty());
      const auto width = (op == 32 || op == 36)   ? 1u
                         : (op == 33 || op == 37) ? 2u
                                                  : 4u;
      ram_load = b.CreateICmpULE(b.CreateAdd(physical, b.getInt64(width)),
                                 b.getInt64(iop::ram_bytes));
    }
    // Like EE quota lowering, retain original facts for a mandatory semantic
    // Pass. Whole-word/SPECIAL fixups can change the actual cost family and
    // retain the checked dynamic instruction path instead of guessing a cost.
    const bool dynamic_cost =
        relocation != fixups.end() && (relocation->second.type == 2 || !op);
    llvm::CallInst *status{};
    if (dynamic_cost) {
      status = b.CreateCall(step, {f->getArg(0), f->getArg(1), word});
    } else {
      auto marker = m->getOrInsertFunction(
          "reemotion_marker_iop_quota_v1",
          llvm::FunctionType::get(i32, {ptr, ptr, i32}, false));
      status = b.CreateCall(marker, {f->getArg(0), f->getArg(1), word});
      status->setMetadata(
          "reemotion.iop.quota",
          llvm::MDNode::get(
              c, {llvm::ConstantAsMetadata::get(b.getInt32(1)),
                  llvm::ConstantAsMetadata::get(b.getInt32(i.pc)),
                  llvm::ConstantAsMetadata::get(b.getInt32(i.word))}));
    }
    // Potential source writes and MMIO still hand back after commit. Failed
    // accesses keep the semantic core's uncommitted instruction/status.
    if (dynamic_cost) {
      b.CreateRet(b.CreateSelect(b.CreateICmpEQ(status, b.getInt32(0)),
                                 b.getInt32(1), status));
    } else if (store) {
      if (disjoint) {
        auto *handoff = llvm::BasicBlock::Create(c, "store.handoff", f);
        auto *continued = llvm::BasicBlock::Create(c, "store.continued", f);
        b.CreateCondBr(
            b.CreateAnd(disjoint, b.CreateICmpEQ(status, b.getInt32(0))),
            continued, handoff);
        b.SetInsertPoint(continued);
        link_success();
        b.SetInsertPoint(handoff);
      }
      b.CreateRet(b.CreateSelect(b.CreateICmpEQ(status, b.getInt32(0)),
                                 b.getInt32(1), status));
    } else {
      auto *failed = llvm::BasicBlock::Create(c, "stopped", f);
      auto *continued = llvm::BasicBlock::Create(c, "continued", f);
      b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), continued, failed);
      b.SetInsertPoint(continued);
      if (ram_load) {
        auto *ram = llvm::BasicBlock::Create(c, "ram.continued", f);
        auto *handoff = llvm::BasicBlock::Create(c, "mmio.read.handoff", f);
        b.CreateCondBr(ram_load, ram, handoff);
        b.SetInsertPoint(handoff);
        b.CreateRet(b.getInt32(1));
        b.SetInsertPoint(ram);
      }
      link_success();
      b.SetInsertPoint(failed);
      b.CreateRet(status);
    }
  }
  auto image = iop::encode_image(source);
  if (!image)
    return failure(
        LoweringError{LoweringErrorKind::invalid_ir, 0, image.error().message});
  m->getOrInsertNamedMetadata("reemotion.iop.package")
      ->addOperand(llvm::MDNode::get(
          c,
          {llvm::MDString::get(c, f->getName()),
           llvm::MDString::get(
               c, llvm::StringRef(reinterpret_cast<const char *>(image->data()),
                                  image->size()))}));
  std::string errors;
  llvm::raw_string_ostream err(errors);
  if (llvm::verifyModule(*m, &err))
    return failure(
        LoweringError{LoweringErrorKind::llvm_verification, 0, errors});
  return m;
}
Result<std::string, LoweringError>
lower_iop_to_llvm(const iop::Module &source, const LoweringOptions &options) {
  llvm::LLVMContext c;
  auto raw = detail::lower_iop_raw(source, c, options);
  if (!raw)
    return failure(raw.error());
  auto target = detail::create_host_target(options.target);
  if (!target)
    return failure(target.error());
  auto finished = detail::finish_llvm_module(**raw, **target, options);
  if (!finished)
    return failure(finished.error());
  std::string text;
  llvm::raw_string_ostream out(text);
  (*finished)->print(out, nullptr);
  return text;
}
} // namespace reemotion::aot
