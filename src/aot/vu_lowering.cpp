#include "reemotion/aot/vu_lowering.hpp"
#include "host_target.hpp"
#include "llvm_module.hpp"
#include "passes/pipeline.hpp"
#include "reemotion/runtime/abi_constants.h"
#include "template/ee_stub.hpp"
#include <algorithm>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <mutex>
namespace reemotion::aot {
namespace {
bool layout_valid(llvm::Module &module, llvm::StructType *state,
                  llvm::StructType *op, llvm::Function *helper,
                  llvm::Function *valid) {
  if (!state || !op || !helper || !valid || helper->isDeclaration() ||
      valid->isDeclaration() || state->isOpaque() ||
      state->getNumElements() != 32 || op->getNumElements() != 7)
    return false;
  auto &c = module.getContext();
  auto *i8 = llvm::Type::getInt8Ty(c);
  auto *i16 = llvm::Type::getInt16Ty(c);
  auto *i32 = llvm::Type::getInt32Ty(c);
  auto *ptr = llvm::PointerType::getUnqual(c);
  auto *i64 = llvm::Type::getInt64Ty(c);
  const std::pair<const char *, llvm::FunctionType *> block_helpers[]{
      {"reemotion_vu_block_begin_v7",
       llvm::FunctionType::get(i32, {ptr, ptr, ptr, ptr, i32, i32, ptr, i32},
                               false)},
      {"reemotion_vu_block_finish_v7",
       llvm::FunctionType::get(i32, {ptr, ptr, i64, i32, i64}, false)},
      {"reemotion_vu_budget_unlimited_v1",
       llvm::FunctionType::get(i32, {i64}, false)},
      {"reemotion_vu_budget_v1",
       llvm::FunctionType::get(i32, {i64, i64}, false)}};
  for (const auto &[name, signature] : block_helpers) {
    auto *helper = module.getFunction(name);
    if (!helper || helper->isDeclaration() ||
        helper->getFunctionType() != signature ||
        helper->getCallingConv() != llvm::CallingConv::C)
      return false;
  }
  llvm::Type *fields[] = {
      i32,
      i32,
      llvm::ArrayType::get(llvm::ArrayType::get(i32, 4), 32),
      llvm::ArrayType::get(i32, 4),
      llvm::ArrayType::get(i16, 16),
      i32,
      i32,
      llvm::ArrayType::get(llvm::ArrayType::get(i8, 4), 32),
      llvm::ArrayType::get(i8, 4),
      llvm::ArrayType::get(i8, 16),
      i32,
      i32,
      i32,
      llvm::ArrayType::get(i8, 16),
      llvm::ArrayType::get(i8, 16),
      llvm::ArrayType::get(llvm::ArrayType::get(i16, 16), 4),
      i32,
      i32,
      llvm::ArrayType::get(i32, 2),
      i32,
      llvm::ArrayType::get(i32, 3),
      i32,
      i32,
      i32,
      i32,
      i32,
      i32,
      llvm::ArrayType::get(llvm::ArrayType::get(i32, 5), 4),
      i32,
      i32,
      i32,
      llvm::ArrayType::get(i32, 3)};
  constexpr unsigned offsets[] = {0,   4,   8,   520, 536,  568,  572,  576,
                                  704, 708, 724, 728, 732,  736,  752,  768,
                                  896, 900, 904, 912, 916,  928,  932,  936,
                                  940, 944, 948, 952, 1032, 1036, 1040, 1044};
  const auto &dl = module.getDataLayout();
  // C field names alone are not an ABI check. Validate concrete target layout
  // before emitting GEPs into state shared with the interpreter and Runtime.
  if (dl.getTypeAllocSize(state) != REEMOTION_VU_STATE_BYTES ||
      dl.getTypeAllocSize(op) != REEMOTION_VU_OPERATION_BYTES)
    return false;
  for (unsigned i = 0; i < 32; ++i)
    if (state->getElementType(i) != fields[i] ||
        dl.getStructLayout(state)->getElementOffset(i) != offsets[i])
      return false;
  for (unsigned i = 0; i < 7; ++i)
    if (op->getElementType(i) != i32 ||
        dl.getStructLayout(op)->getElementOffset(i) != 4 * i)
      return false;
  return helper->getFunctionType() ==
             llvm::FunctionType::get(i32, {ptr, ptr, ptr, ptr, i32}, false) &&
         valid->getFunctionType() ==
             llvm::FunctionType::get(i32, {ptr}, false) &&
         helper->getCallingConv() == llvm::CallingConv::C &&
         valid->getCallingConv() == llvm::CallingConv::C;
}
// Relocation-free object descriptors refer to native symbols by name. The
// linker replaces these with package-relative addresses in its final 40-byte
// directory.
void descriptor(llvm::Module &module, const ps2::VuBlock &block,
                const std::string &name) {
  auto &c = module.getContext();
  auto number = [&](std::uint32_t value) {
    return llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(llvm::Type::getInt32Ty(c), value));
  };
  module.getOrInsertNamedMetadata("reemotion.vu.package")
      ->addOperand(llvm::MDNode::get(
          c, {number(block.micro_pc), number(block.crc32c),
              llvm::MDString::get(c, name),
              llvm::MDString::get(
                  c, llvm::StringRef(
                         reinterpret_cast<const char *>(block.bytes.data()),
                         block.bytes.size())),
              number(static_cast<std::uint32_t>(block.unit))}));
}
void generate(llvm::Module &module, const ps2::VuBlock &block,
              llvm::Function *helper, llvm::StructType *op_type,
              const std::string &name) {
  auto &c = module.getContext();
  llvm::IRBuilder<> b(c);
  auto *ptr = b.getPtrTy();
  auto *u32 = b.getInt32Ty();
  auto *u64 = b.getInt64Ty();
  llvm::SmallVector<llvm::Type *, 8> parameters{ptr, ptr, ptr, u64, ptr};
  if (block.unit == ps2::VuUnit::vu1)
    parameters.push_back(ptr);
  auto *f =
      llvm::Function::Create(llvm::FunctionType::get(u32, parameters, false),
                             llvm::GlobalValue::ExternalLinkage, name, module);
  f->addFnAttr(llvm::Attribute::NoUnwind);
  f->addFnAttr(llvm::Attribute::StrictFP);
  auto *micro = f->getArg(0);
  auto *data = f->getArg(1);
  auto *state = f->getArg(2);
  auto *limit = f->getArg(3);
  auto *reply = f->getArg(4);
  micro->setName("micro");
  data->setName("data");
  state->setName("state");
  limit->setName("pair_limit");
  reply->setName("reply");
  auto *check = llvm::BasicBlock::Create(c, "verify.upload", f);
  b.SetInsertPoint(check);
  auto *saved = b.CreateAlloca(u64, nullptr, "saved.fp");
  saved->setAlignment(llvm::Align(8));
  auto *bytes = llvm::ConstantDataArray::get(
      c,
      llvm::ArrayRef(reinterpret_cast<const std::uint8_t *>(block.bytes.data()),
                     block.bytes.size()));
  auto *blob = new llvm::GlobalVariable(module, bytes->getType(), true,
                                        llvm::GlobalValue::ExternalLinkage,
                                        bytes, name + "_bytes");
  blob->setSection(block.unit == ps2::VuUnit::vu1 ? ".reemotion.vu1"
                                                  : ".reemotion.vu0");
  blob->setAlignment(llvm::Align(8));
  auto *status =
      b.CreateCall(module.getFunction(block.unit == ps2::VuUnit::vu1
                                          ? "reemotion_vu1_block_begin_v7"
                                          : "reemotion_vu_block_begin_v7"),
                   {micro, state, reply, blob, b.getInt32(block.micro_pc),
                    b.getInt32(block.bytes.size()), saved,
                    b.getInt32(module.getTargetTriple().isAArch64())});
  auto *rejected = llvm::BasicBlock::Create(c, "rejected.entry", f);
  auto *select = llvm::BasicBlock::Create(c, "select.budget", f);
  b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), select, rejected);
  b.SetInsertPoint(rejected);
  b.CreateRet(status);
  auto finish = [&](unsigned reason, unsigned retired) {
    // C owns reply publication and restores the caller's FP token on every
    // post-entry exit; lowering supplies only the translated path's outcome.
    b.CreateRet(b.CreateCall(module.getFunction("reemotion_vu_block_finish_v7"),
                             {state, reply, b.getInt64(retired),
                              b.getInt32(reason), b.CreateLoad(u64, saved)}));
  };
  auto operation = [&](const ReEmotionVuOperationV1 &op,
                       const std::string &suffix) {
    llvm::Constant *fields[] = {
        b.getInt32(op.opcode),
        b.getInt32(op.destination),
        b.getInt32(op.source),
        b.getInt32(op.target),
        b.getInt32(op.mask),
        b.getInt32(op.component),
        b.getInt32(static_cast<std::uint32_t>(op.immediate))};
    auto *g = new llvm::GlobalVariable(
        module, op_type, true, llvm::GlobalValue::PrivateLinkage,
        llvm::ConstantStruct::get(op_type, fields), name + suffix);
    g->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    g->setAlignment(llvm::Align(4));
    return g;
  };
  llvm::SmallVector<std::pair<llvm::Value *, llvm::Value *>, 8> operations;
  // Native code borrows runtime storage; operation constants are private
  // immutable module data, never pointers into offline discovery results.
  // Constants let LLVM specialize the C pair evaluator without duplicating
  // arithmetic, readiness or commit rules in a second native implementation.
  for (unsigned i = 0; i < block.pairs.size(); ++i)
    operations.emplace_back(
        operation(block.pairs[i].upper, "_u" + std::to_string(i)),
        operation(block.pairs[i].lower, "_l" + std::to_string(i)));
  auto *unlimited = llvm::BasicBlock::Create(c, "unlimited", f);
  auto *bounded = llvm::BasicBlock::Create(c, "bounded", f);
  b.SetInsertPoint(select);
  auto *unbounded = b.CreateCall(
      module.getFunction("reemotion_vu_budget_unlimited_v1"), {limit});
  b.CreateCondBr(b.CreateICmpNE(unbounded, b.getInt32(0)), unlimited, bounded);
  // Separate unlimited and diagnostic-budget paths avoid per-pair checks in
  // production. A stop before the slot leaves captured branch state resumable.
  for (unsigned mode = 0; mode < 2; ++mode) {
    b.SetInsertPoint(mode ? bounded : unlimited);
    for (unsigned i = 0; i < block.pairs.size(); ++i) {
      if (mode) {
        auto *allowed = llvm::BasicBlock::Create(c, "budget.allowed", f);
        auto *stopped = llvm::BasicBlock::Create(c, "pair.limit", f);
        auto *budget =
            b.CreateCall(module.getFunction("reemotion_vu_budget_v1"),
                         {limit, b.getInt64(i)});
        b.CreateCondBr(b.CreateICmpEQ(budget, b.getInt32(0)), allowed, stopped);
        b.SetInsertPoint(stopped);
        finish(4, i);
        b.SetInsertPoint(allowed);
      }
      llvm::SmallVector<llvm::Value *, 8> arguments{
          data, state, operations[i].first, operations[i].second,
          b.getInt32(block.pairs[i].end())};
      if (block.unit == ps2::VuUnit::vu1)
        arguments.push_back(f->getArg(5));
      auto *status = b.CreateCall(helper, arguments);
      auto *next = llvm::BasicBlock::Create(c, "pair.committed", f);
      auto *failure = llvm::BasicBlock::Create(c, "unsupported.pair", f);
      b.CreateCondBr(b.CreateICmpEQ(status, b.getInt32(0)), next, failure);
      b.SetInsertPoint(failure);
      // The evaluator validates a pair before effects. Retired excludes this
      // failed pair while preserving all earlier committed pairs in the block.
      finish(2, i);
      b.SetInsertPoint(next);
    }
    finish(block.terminator == ps2::VuTerminator::end ? 0 : 3,
           block.pairs.size());
  }
  descriptor(module, block, name);
}
Result<std::unique_ptr<llvm::Module>, LoweringError>
construct(llvm::LLVMContext &c, std::uint32_t id,
          std::span<const ps2::VuBlock> blocks, llvm::TargetMachine &machine) {
  auto stub = detail::load_ee_stub(detail::embedded_ee_stub(), c,
                                   machine.createDataLayout(),
                                   machine.getTargetTriple());
  if (!stub)
    return failure(stub.error());
  auto &m = *stub->module;
  auto *pointer = llvm::PointerType::getUnqual(c);
  auto *u32 = llvm::Type::getInt32Ty(c);
  auto *unit_helper = m.getFunction("reemotion_vu1_pair_v7");
  auto *unit_begin = m.getFunction("reemotion_vu1_block_begin_v7");
  auto *old_begin = m.getFunction("reemotion_vu_block_begin_v7");
  auto *vif_type =
      llvm::StructType::getTypeByName(c, "struct.ReEmotionVuVifInputs");
  if (!vif_type || vif_type->isOpaque() || vif_type->getNumElements() != 2 ||
      vif_type->getElementType(0) != u32 ||
      vif_type->getElementType(1) != u32 ||
      m.getDataLayout().getTypeAllocSize(vif_type) !=
          REEMOTION_VU_VIF_INPUT_BYTES ||
      m.getDataLayout().getStructLayout(vif_type)->getElementOffset(1) != 4)
    return failure(LoweringError{LoweringErrorKind::stub_module, 0,
                                 "Invalid VU VIF input layout"});
  if (!unit_helper || unit_helper->isDeclaration() || !unit_begin ||
      unit_begin->isDeclaration() || !old_begin ||
      unit_begin->getFunctionType() != old_begin->getFunctionType() ||
      unit_helper->getFunctionType() !=
          llvm::FunctionType::get(
              u32, {pointer, pointer, pointer, pointer, u32, pointer}, false))
    return failure(LoweringError{LoweringErrorKind::stub_module, 0,
                                 "Invalid VU1 shared template"});
  auto *helper = m.getFunction("reemotion_vu_pair_v7");
  auto *valid = m.getFunction("reemotion_vu_state_valid_v7");
  auto *state = llvm::StructType::getTypeByName(c, "struct.ReEmotionVuStateV7");
  auto *op =
      llvm::StructType::getTypeByName(c, "struct.ReEmotionVuOperationV1");
  if (!layout_valid(m, state, op, helper, valid))
    return failure(LoweringError{LoweringErrorKind::stub_module, 0,
                                 "Invalid VU v7 shared template"});
  for (auto &f : m)
    if (!f.isDeclaration())
      f.setLinkage(llvm::GlobalValue::InternalLinkage);
  detail::bind_stub_fp_environment(m);
  for (unsigned i = 0; i < blocks.size(); ++i) {
    const auto &block = blocks[i];
    const auto capacity = ps2::vu_memory_bytes(block.unit);
    if (!capacity || block.bytes.empty() || block.bytes.size() % 8 ||
        block.micro_pc > capacity - 8 || (block.micro_pc & 7) ||
        block.bytes.size() > capacity - block.micro_pc ||
        block.crc32c != ps2::vu_crc32c(block.bytes))
      return failure(LoweringError{LoweringErrorKind::invalid_ir,
                                   block.micro_pc,
                                   "Invalid VU block source extent/hash"});
    std::vector<std::byte> micro(capacity);
    // Rebuild the block from its supplied source bytes instead of trusting a
    // caller's cached decoded pairs. The surrounding snapshot stays unknown;
    // it must not invent a terminator or a dependency outside this block.
    std::copy(block.bytes.begin(), block.bytes.end(),
              micro.begin() + block.micro_pc);
    std::vector<std::uint8_t> known(capacity);
    std::fill_n(known.begin() + block.micro_pc, block.bytes.size(), 1);
    const unsigned end = block.micro_pc + block.bytes.size();
    auto decoded = ps2::build_vu_block(micro, block.micro_pc,
                                       std::span(&end, 1), known, block.unit);
    if (!decoded || decoded->bytes != block.bytes ||
        decoded->terminator != block.terminator)
      return failure(LoweringError{LoweringErrorKind::unsupported,
                                   block.micro_pc,
                                   "Unsupported or inconsistent VU block"});
    // Stable content ordering supplies the index. Call-site PCs are provenance
    // and are not part of a block's native identity.
    generate(m, *decoded,
             block.unit == ps2::VuUnit::vu1
                 ? m.getFunction("reemotion_vu1_pair_v7")
                 : helper,
             op,
             (block.unit == ps2::VuUnit::vu1 ? "reemotion_vu1_m"
                                             : "reemotion_vu0_m") +
                 std::to_string(id) + "_b" + std::to_string(i) + "_v7");
    m.getOrInsertNamedMetadata(block.unit == ps2::VuUnit::vu1
                                   ? "reemotion.vu1.blocks"
                                   : "reemotion.vu0.blocks")
        ->addOperand(llvm::MDNode::get(
            c, {llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                    llvm::Type::getInt32Ty(c), block.micro_pc)),
                llvm::MDString::get(
                    c, block.unit == ps2::VuUnit::vu1
                           ? "vu1-host-nearest-saturating-experimental-v1"
                           : "vu0-host-nearest-saturating-experimental-v1")}));
  }
  return std::move(stub->module);
}
std::string text(llvm::Module &m) {
  std::string value;
  llvm::raw_string_ostream out(value);
  m.print(out, nullptr);
  return value;
}
} // namespace
Result<std::unique_ptr<llvm::Module>, LoweringError>
detail::lower_vu_raw(unsigned id, std::span<const ps2::VuBlock> blocks,
                     llvm::LLVMContext &c, llvm::TargetMachine &target) {
  return construct(c, id, blocks, target);
}
Result<std::vector<ps2::VuBlock>, LoweringError>
discover_vu0_blocks(const ir::Module &source,
                    const VuDiscoveryOptions &analysis) {
  auto report = discover_vu0_programs(source, analysis);
  if (!report)
    return failure(LoweringError{LoweringErrorKind::invalid_ir, 0,
                                 report.error().message});
  return collect_vu0_blocks(*report);
}
Result<std::string, LoweringError>
lower_vu0_kernels_to_llvm(const ir::Module &source,
                          const LoweringOptions &options,
                          const VuDiscoveryOptions &analysis) {
  if (options.fp_profile)
    return failure(LoweringError{LoweringErrorKind::unsupported, 0,
                                 "COP1 profile does not select VU arithmetic"});
  auto blocks = discover_vu0_blocks(source, analysis);
  if (!blocks)
    return failure(blocks.error());
  if (blocks->empty())
    return failure(LoweringError{LoweringErrorKind::unsupported,
                                 source.entry_pc,
                                 "No supported statically known VU0 block"});
  auto machine = detail::create_host_target(options.target);
  if (!machine)
    return failure(machine.error());
  llvm::LLVMContext c;
  auto module = construct(c, source.id, *blocks, **machine);
  if (!module)
    return failure(module.error());
  auto finished = detail::finish_llvm_module(**module, **machine, options);
  if (!finished)
    return failure(finished.error());
  return text(**finished);
}
Result<std::string, LoweringError> lower_module_with_vu_to_llvm(
    const ir::Module &source, std::span<const ps2::VuBlock> blocks,
    const LoweringOptions &options, const ir::ProfileBindings &bindings,
    std::span<const ir::Module> additional_ee) {
  if (blocks.empty())
    return lower_module_to_llvm(source, options, bindings, additional_ee);
  llvm::LLVMContext c;
  auto ee = detail::lower_ee_raw(source, c, options, bindings);
  if (!ee)
    return failure(ee.error());
  auto module = std::move(*ee);
  auto added = detail::add_ee_images(*module, source, options, additional_ee);
  if (!added)
    return failure(added.error());
  for (auto &f : *module)
    if (!f.isDeclaration())
      f.setLinkage(llvm::GlobalValue::ExternalLinkage);
  auto machine = detail::create_host_target(options.target);
  if (!machine)
    return failure(machine.error());
  llvm::LLVMContext vu_context;
  auto vu = construct(vu_context, source.id, blocks, **machine);
  if (!vu)
    return failure(vu.error());
  auto combined = detail::combine_guest_domain(*module, std::move(*vu));
  if (!combined)
    return failure(LoweringError{LoweringErrorKind::llvm_verification, 0,
                                 combined.error().message});
  auto finished = detail::finish_llvm_module(*module, **machine, options);
  if (!finished)
    return failure(finished.error());
  return text(**finished);
}
Result<std::vector<std::byte>, CodegenError>
compile_vu0_kernels_to_object(const ir::Module &source,
                              const LoweringOptions &options,
                              const VuDiscoveryOptions &analysis) {
  if (options.module_output != LlvmModuleOutput::combined)
    return failure(
        CodegenError{CodegenErrorKind::lowering, 0,
                     "Object emission requires combined AOT/stub IR"});
  if (options.fp_profile)
    return failure(CodegenError{CodegenErrorKind::lowering, 0,
                                "COP1 profile does not select VU arithmetic"});
  auto blocks = discover_vu0_blocks(source, analysis);
  if (!blocks)
    return failure(CodegenError{CodegenErrorKind::lowering,
                                blocks.error().guest_pc,
                                blocks.error().message});
  if (blocks->empty())
    return failure(CodegenError{CodegenErrorKind::lowering, source.entry_pc,
                                "No supported statically known VU0 block"});
  auto machine = detail::create_host_target(options.target);
  if (!machine)
    return failure(
        CodegenError{CodegenErrorKind::target, 0, machine.error().message});
  llvm::LLVMContext c;
  auto raw = construct(c, source.id, *blocks, **machine);
  if (!raw)
    return failure(CodegenError{CodegenErrorKind::lowering,
                                raw.error().guest_pc, raw.error().message});
  auto completed = detail::finish_llvm_module(**raw, **machine, options);
  if (!completed)
    return failure(CodegenError{CodegenErrorKind::lowering,
                                completed.error().guest_pc,
                                completed.error().message});
  auto m = std::move(*completed);
  auto packaged = detail::run_package_metadata_pass(*m);
  if (!packaged)
    return failure(CodegenError{CodegenErrorKind::lowering,
                                packaged.error().guest_pc,
                                packaged.error().message});
  llvm::SmallVector<char, 0> bytes;
  llvm::raw_svector_ostream out(bytes);
  llvm::legacy::PassManager pipeline;
  if ((*machine)->addPassesToEmitFile(pipeline, out, nullptr,
                                      llvm::CodeGenFileType::ObjectFile))
    return failure(CodegenError{CodegenErrorKind::target, 0,
                                "Cannot emit VU block object"});
  pipeline.run(*m);
  const auto *begin = reinterpret_cast<const std::byte *>(bytes.data());
  return std::vector<std::byte>(begin, begin + bytes.size());
}
} // namespace reemotion::aot
