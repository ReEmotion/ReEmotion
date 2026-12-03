#include "compiler_fixture.hpp"
#include "llvm_module.hpp"
#include "machine_test_entry.hpp"
#include "mapping_test_view.hpp"
#include "passes/bitstream_pattern.hpp"
#include "passes/pipeline.hpp"
#include "reemotion/ir/static_tlb.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/profiling_trace.hpp"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "template/ee_stub.hpp"
#include "template/stub_template.hpp"
#include <doctest/doctest.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Support/MemoryBufferRef.h>

#include <llvm/Bitcode/BitcodeWriter.h>

#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>

// Explicit mock provider state. Neither MMIO provider can reach this context.
#include "hle_mock.hpp"
extern "C" uint32_t reemotion_ee_syscall_v2(ReEmotionHleMachine *machine,
                                            ReEmotionEeContextV1 *state,
                                            uint32_t code20,
                                            ReEmotionServiceReplyV1 *reply) {
  ++machine->calls;
  machine->observed = state;
  machine->selector = static_cast<uint32_t>(state->gpr[3]);
  machine->code20 = code20;
  machine->argument = static_cast<uint64_t>(state->gpr[4]);
  machine->pc = state->pc;
  machine->control = state->control_flags;
  machine->target = state->captured_target;
  state->service_sequence += machine->callback_calls;
  reply->progress = machine->progress;
  reply->flags = machine->flags;
  reply->operation_token = machine->token;
  if (machine->progress == 1) {
    state->gpr[2] = (state->gpr[2] & (ReEmotionB128(~uint64_t(0)) << 64)) |
                    machine->return_bits;
    state->gpr[0] = 99; // The bridge must restore architectural r0.
  }
  if (machine->defect == 1)
    reply->reserved = 1;
  if (machine->defect == 2) {
    state->pc = 0x7770;
    ++state->control_generation;
  }
  if (machine->defect == 3)
    reply->abi_version = 99;
  return machine->action;
}

namespace {
uint32_t direct_mock(ReEmotionHleMachine *machine, uint32_t selector,
                     uint32_t argument, ReEmotionServiceReplyV1 *reply) {
  ++machine->calls;
  machine->selector = selector;
  machine->argument = argument;
  machine->observed = nullptr;
  if (machine->sequence)
    *machine->sequence += machine->callback_calls;
  *reply = {};
  reply->struct_bytes = REEMOTION_SERVICE_REPLY_BYTES;
  reply->abi_version = REEMOTION_HLE_DIRECT_REPLY_VERSION;
  reply->progress = machine->progress;
  if (machine->progress == 1 && selector != 4 && selector != 0x23) {
    reply->payload = 1;
    reply->result_lo = machine->return_bits;
  }
  if (machine->defect == 1)
    reply->reserved = 1;
  if (machine->defect == 2)
    reply->flags = 1; // CPU editing is not in this ABI.
  if (machine->defect == 3)
    reply->abi_version = 99;
  return machine->action;
}
} // namespace
extern "C" uint32_t reemotion_hle_kexit_v1(ReEmotionHleMachine *machine,
                                           uint64_t identity,
                                           uint64_t generation, uint32_t a0,
                                           ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x04, a0, reply);
}
extern "C" uint32_t
reemotion_hle_create_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation, uint32_t a0,
                               ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x20, a0, reply);
}
extern "C" uint32_t
reemotion_hle_delete_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation, uint32_t a0,
                               ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x21, a0, reply);
}
extern "C" uint32_t
reemotion_hle_start_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                              uint64_t generation, uint32_t a0, uint32_t a1,
                              ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  (void)a1;
  return direct_mock(machine, 0x22, a0, reply);
}
extern "C" uint32_t
reemotion_hle_exit_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation,
                             ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x23, 0, reply);
}
extern "C" uint32_t reemotion_hle_change_thread_priority_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, uint32_t a1, ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  (void)a1;
  return direct_mock(machine, 0x29, a0, reply);
}
extern "C" uint32_t reemotion_hle_rotate_thread_ready_queue_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x2b, a0, reply);
}
extern "C" uint32_t
reemotion_hle_get_thread_id_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation,
                               ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x2f, 0, reply);
}
extern "C" uint32_t
reemotion_hle_sleep_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                              uint64_t generation,
                              ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x32, 0, reply);
}
extern "C" uint32_t
reemotion_hle_wakeup_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                               uint64_t generation, uint32_t a0,
                               ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x33, a0, reply);
}
extern "C" uint32_t reemotion_hle_cancel_wakeup_thread_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x35, a0, reply);
}
extern "C" uint32_t
reemotion_hle_setup_thread_v1(ReEmotionHleMachine *machine, uint64_t identity,
                              uint64_t generation, uint32_t a0, uint32_t a1,
                              uint32_t a2, uint32_t a3, uint32_t a4,
                              ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  (void)a1;
  (void)a2;
  (void)a3;
  (void)a4;
  return direct_mock(machine, 0x3c, a0, reply);
}
extern "C" uint32_t
reemotion_hle_create_sema_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x40, a0, reply);
}
extern "C" uint32_t
reemotion_hle_delete_sema_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x41, a0, reply);
}
extern "C" uint32_t
reemotion_hle_signal_sema_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x42, a0, reply);
}
extern "C" uint32_t reemotion_hle_wait_sema_v1(ReEmotionHleMachine *machine,
                                               uint64_t identity,
                                               uint64_t generation, uint32_t a0,
                                               ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x44, a0, reply);
}
extern "C" uint32_t reemotion_hle_poll_sema_v1(ReEmotionHleMachine *machine,
                                               uint64_t identity,
                                               uint64_t generation, uint32_t a0,
                                               ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x45, a0, reply);
}

extern "C" uint32_t
reemotion_hle_setup_heap_v1(ReEmotionHleMachine *machine, uint64_t identity,
                            uint64_t generation, uint32_t a0, uint32_t a1,
                            ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  (void)a1;
  return direct_mock(machine, 0x3d, a0, reply);
}

extern "C" uint32_t
reemotion_hle_end_of_heap_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation,
                             ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x3e, 0, reply);
}

extern "C" uint32_t
reemotion_hle_flush_cache_v1(ReEmotionHleMachine *machine, uint64_t identity,
                             uint64_t generation, uint32_t a0,
                             ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x64, a0, reply);
}

extern "C" uint32_t
reemotion_hle_get_memory_size_v1(ReEmotionHleMachine *machine,
                                 uint64_t identity, uint64_t generation,
                                 ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x7f, 0, reply);
}

extern "C" uint32_t reemotion_hle_set_osd_config_param_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x4a, a0, reply);
}

extern "C" uint32_t reemotion_hle_get_osd_config_param_v1(
    ReEmotionHleMachine *machine, uint64_t identity, uint64_t generation,
    uint32_t a0, ReEmotionServiceReplyV1 *reply) {
  (void)identity;
  (void)generation;
  return direct_mock(machine, 0x4b, a0, reply);
}

namespace {
using namespace reemotion;
using namespace reemotion::aot;
ir::Module fixture(std::initializer_list<std::uint32_t> words,
                   std::uint32_t base = 0x1000) {
  ir::SourceImage image;
  for (const auto word : words)
    for (unsigned byte = 0; byte < 4; ++byte)
      image.bytes.push_back(std::byte((word >> (8 * byte)) & 255));
  const auto size = static_cast<std::uint32_t>(image.bytes.size());
  image.regions.push_back({base, size, 0, size, 7, 4, base});
  const ir::CodeRange range{base, size};
  auto module = ir::lift_image(std::move(image), base, {&range, 1});
  REQUIRE(module);
  return std::move(*module);
}
std::unique_ptr<llvm::Module> parse(const std::string &text,
                                    llvm::LLVMContext &context) {
  llvm::SMDiagnostic error;
  auto module = llvm::parseAssemblyString(text, error, context);
  REQUIRE_MESSAGE(module != nullptr, error.getMessage().str());
  CHECK_FALSE(llvm::verifyModule(*module));
  return module;
}
// A source check splits a guest region without changing its successful
// instruction order. Inspect that path explicitly; failure edges are tested
// separately and are never merged into this view.
llvm::BasicBlock *source_successor(llvm::BasicBlock &bb) {
  auto *branch = llvm::dyn_cast<llvm::BranchInst>(bb.getTerminator());
  if (!branch || !branch->isConditional())
    return nullptr;
  auto *next = branch->getSuccessor(0);
  return next->getName().starts_with("source_current") ||
                 next->getName().starts_with("fetch_allowed")
             ? next
             : nullptr;
}
struct InstructionPath {
  llvm::SmallVector<llvm::Instruction *, 64> instructions;
  explicit InstructionPath(llvm::BasicBlock &bb) {
    auto *current = &bb;
    do {
      for (auto &i : *current)
        instructions.push_back(&i);
      current = source_successor(*current);
    } while (current);
  }
  auto begin() { return llvm::make_pointee_range(instructions).begin(); }
  auto end() { return llvm::make_pointee_range(instructions).end(); }
};
llvm::BasicBlock &block(llvm::Module &m, llvm::StringRef name) {
  for (auto &bb : *m.getFunction("reemotion_lowered_m1"))
    if (bb.getName() == name) {
      // Return the first body, rather than the final instruction in a region.
      if (name.starts_with("pc_")) {
        auto *next = source_successor(bb);
        return next ? *next : bb;
      }
      return bb;
    }
  FAIL("Expected LLVM block was not found");
  std::abort();
}
llvm::CallInst *call(llvm::BasicBlock &bb) {
  for (auto &i : InstructionPath(bb))
    if (auto *c = llvm::dyn_cast<llvm::CallInst>(&i))
      if (auto *f = c->getCalledFunction())
        if (f->getName() == "reemotion_stub_guest_read_static_v1" ||
            f->getName() == "reemotion_stub_guest_write_static_v1")
          return c;
  return nullptr;
}
llvm::CallInst *named_call(llvm::BasicBlock &bb, llvm::StringRef name) {
  for (auto &i : InstructionPath(bb))
    if (auto *c = llvm::dyn_cast<llvm::CallInst>(&i))
      if (c->getCalledFunction() && c->getCalledFunction()->getName() == name)
        return c;
  return nullptr;
}
llvm::BasicBlock &after_quota(llvm::BasicBlock &bb) {
  auto *current = &bb;
  while (auto *branch =
             llvm::dyn_cast<llvm::BranchInst>(current->getTerminator())) {
    if (!branch->isConditional() ||
        (!branch->getSuccessor(0)->getName().starts_with("quota_available") &&
         !branch->getSuccessor(0)->getName().starts_with("fetch_allowed") &&
         !branch->getSuccessor(0)->getName().starts_with("source_current")))
      break;
    current = branch->getSuccessor(0);
  }
  return *current;
}
bool context_offset(llvm::Value *ptr, unsigned offset) {
  auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(ptr);
  if (!gep || gep->getPointerOperand()->getName() != "context")
    return false;
  const auto &layout = gep->getModule()->getDataLayout();
  llvm::APInt value(layout.getIndexTypeSizeInBits(gep->getType()), 0);
  return gep->accumulateConstantOffset(layout, value) &&
         value.getZExtValue() == offset;
}
llvm::Value *stored(llvm::BasicBlock &bb, unsigned offset) {
  llvm::Value *value = nullptr;
  for (auto &i : InstructionPath(bb))
    if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i)) {
      if (context_offset(store->getPointerOperand(), offset))
        value = store->getValueOperand();
    } else if (auto *c = llvm::dyn_cast<llvm::CallInst>(&i)) {
      if (!c->getCalledFunction())
        continue;
      const auto name = c->getCalledFunction()->getName();
      // Inspect published helper arguments rather than assuming IRBuilder
      // implements field stores. Native execution tests check their effects.
      if (name == "reemotion_stub_position_v1") {
        if (offset == 8)
          value = c->getArgOperand(1);
        if (offset == 12)
          value = c->getArgOperand(2);
        if (offset == 16)
          value = c->getArgOperand(3);
        if (offset == 24)
          value = c->getArgOperand(4);
      } else if (name == "reemotion_stub_zero_v1" && offset == 0x40)
        value =
            llvm::ConstantInt::get(llvm::Type::getInt128Ty(bb.getContext()), 0);
    }
  return value;
}
std::uint64_t number(llvm::Value *v) {
  auto *c = llvm::dyn_cast_or_null<llvm::ConstantInt>(v);
  REQUIRE(c);
  return c ? c->getValue().getLimitedValue() : 0;
}
std::string lower(const ir::Module &m,
                  LlvmOptimization opt = LlvmOptimization::none) {
  ir::ProfileBindings bindings;
  bindings.module_id = m.id;
  auto result = lower_module_to_llvm(m, {opt}, bindings);
  REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
  return *result;
}
std::unique_ptr<llvm::Module> raw_stub(llvm::LLVMContext &context) {
  const auto bytes = reemotion::aot::detail::embedded_ee_stub();
  auto parsed = llvm::parseBitcodeFile(
      llvm::MemoryBufferRef(
          llvm::StringRef(reinterpret_cast<const char *>(bytes.data()),
                          bytes.size()),
          "shared-stub"),
      context);
  const bool valid = static_cast<bool>(parsed);
  const auto error = valid ? std::string{} : llvm::toString(parsed.takeError());
  REQUIRE_MESSAGE(valid, error);
  return std::move(*parsed);
}
} // namespace

TEST_CASE("Shared template is unbound and uses explicit scalar C interfaces") {
  llvm::LLVMContext c;
  auto stub = raw_stub(c);
  CHECK(stub->getTargetTriple().empty());
  CHECK(stub->getDataLayoutStr().empty());
  CHECK(stub->getNamedMetadata("llvm.module.flags") == nullptr);
  REQUIRE(stub->getNamedMetadata("reemotion.stub.template"));
  for (auto &f : *stub) {
    CHECK_FALSE(f.hasFnAttribute("target-cpu"));
    CHECK_FALSE(f.hasFnAttribute("target-features"));
    for (auto &argument : f.args()) {
      CHECK_FALSE(argument.hasStructRetAttr());
      CHECK_FALSE(argument.hasByValAttr());
    }
  }
  auto *clone = stub->getFunction("clone_context");
  REQUIRE(clone);
  CHECK(clone->getReturnType()->isVoidTy());
  CHECK(clone->arg_size() == 2);
  auto *write = stub->getFunction("reemotion_mmio_write_v1");
  REQUIRE(write);
  CHECK(write->arg_size() == 5);
  CHECK(write->getArg(3)->getType()->isIntegerTy(64));
  CHECK(write->getArg(4)->getType()->isIntegerTy(64));
  CHECK_FALSE(llvm::verifyModule(*stub));
}

TEST_CASE("EE-only optimization discards private VU template entry points") {
  {
    const auto mode = LlvmOptimization::o3;
    auto text = reemotion::aot::lower_module_to_llvm(fixture({0}), {mode});
    REQUIRE(text);
    llvm::LLVMContext c;
    auto module = parse(*text, c);
    for (const auto name : {"reemotion_vu_pair_v7",
                            "reemotion_vu_state_valid_v7", "vu_numeric4"}) {
      auto *helper = module->getFunction(name);
      // Unused seed helpers are pruned in every mode to avoid dead imports.
      CHECK(helper == nullptr);
    }
  }
}

#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
TEST_CASE("The same embedded template binds to AArch64 without aggregate ABI "
          "coercion") {
  LLVMInitializeAArch64TargetInfo();
  LLVMInitializeAArch64Target();
  LLVMInitializeAArch64TargetMC();
  const llvm::Triple triple("aarch64-unknown-linux-gnu");
  std::string error;
  const auto *target = llvm::TargetRegistry::lookupTarget(triple, error);
  REQUIRE(target);
  std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(
      triple, "generic", "", llvm::TargetOptions{}, llvm::Reloc::PIC_));
  REQUIRE(machine);
  llvm::LLVMContext c;
  auto stub = reemotion::aot::detail::load_ee_stub(
      reemotion::aot::detail::embedded_ee_stub(), c,
      machine->createDataLayout(), triple);
  REQUIRE_MESSAGE(stub, (stub ? "" : stub.error().message));
  CHECK(stub->module->getTargetTriple() == triple);
  CHECK(stub->module->getDataLayout() == machine->createDataLayout());
  CHECK(stub->module->getDataLayout()
            .getStructLayout(stub->context_type)
            ->getSizeInBytes() == REEMOTION_EE_CONTEXT_BYTES);
  CHECK_FALSE(stub->clone->getParamStructRetType(0));
  CHECK_FALSE(llvm::verifyModule(*stub->module));
}
#endif

TEST_CASE("Shared template normalization rejects target-dependent ABI and "
          "instructions") {
  for (unsigned defect = 0; defect < 7; ++defect) {
    llvm::LLVMContext c;
    auto stub = raw_stub(c);
    // Seed layout from the normal x86_64 TargetMachine, before normalization.
    llvm::LLVMContext output_context;
    auto output = parse(lower(fixture({0})), output_context);
    stub->setTargetTriple(output->getTargetTriple());
    stub->setDataLayout(output->getDataLayout());
    auto *clone = stub->getFunction("clone_context");
    REQUIRE(clone);
    switch (defect) {
    case 0:
      clone->addParamAttr(0, llvm::Attribute::getWithStructRetType(
                                 c, llvm::StructType::getTypeByName(
                                        c, "struct.ReEmotionEeContextV1")));
      break;
    case 1:
      clone->setCallingConv(llvm::CallingConv::Fast);
      break;
    case 2:
      stub->setModuleInlineAsm("nop");
      break;
    case 3:
      stub->setTargetTriple(llvm::Triple("i386-unknown-linux-gnu"));
      break;
    case 4:
      stub->setDataLayout("E-p:64:64");
      break;
    case 5:
      llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getInt128Ty(c), {}, false),
          llvm::GlobalValue::ExternalLinkage, "aggregate_abi", *stub);
      break;
    case 6:
      llvm::Function::Create(
          llvm::FunctionType::get(
              llvm::FixedVectorType::get(llvm::Type::getFloatTy(c), 4), {},
              false),
          llvm::GlobalValue::ExternalLinkage, "vector_abi", *stub);
      break;
    }
    std::string error;
    CHECK_FALSE(reemotion::aot::detail::normalize_stub_template(*stub, error));
    CHECK_FALSE(error.empty());
  }
  llvm::LLVMContext c;
  auto stub = raw_stub(c);
  llvm::LLVMContext output_context;
  auto output = parse(lower(fixture({0})), output_context);
  stub->setTargetTriple(output->getTargetTriple());
  stub->setDataLayout(output->getDataLayout());
  stub->getFunction("clone_context")->addFnAttr("target-features", "+sse2");
  std::string error;
  REQUIRE(reemotion::aot::detail::normalize_stub_template(*stub, error));
  CHECK(stub->getTargetTriple().empty());
  CHECK(stub->getDataLayoutStr().empty());
  CHECK_FALSE(
      stub->getFunction("clone_context")->hasFnAttribute("target-features"));
  // O0's implicit noinline must not survive on access/instruction helpers.
  // Validation remains; IOP decoder expansion exposes constant instructions.
  for (auto name :
       {"reemotion_map_address", "reemotion_view_address",
        "reemotion_ee_address_status", "reemotion_cop0_bank_valid",
        "reemotion_cop0_kernel", "reemotion_ee_interrupt_ready",
        "reemotion_iop_execute_v1", "reemotion_iop_execute_word_v1",
        "reemotion_iop_execute_core_v1", "reemotion_iop_compiled_v1",
        "reemotion_iop_native_state_valid_v1",
        "reemotion_iop_instruction_cycles_v1",
        "reemotion_iop_relocated_word_v1"}) {
    auto *helper = stub->getFunction(name);
    REQUIRE(helper);
    CHECK_FALSE(helper->hasFnAttribute(llvm::Attribute::NoInline));
    CHECK(helper->hasFnAttribute(llvm::Attribute::InlineHint));
  }
  for (auto name :
       {"reemotion_iop_execute_v1", "reemotion_iop_execute_word_v1",
        "reemotion_iop_execute_core_v1", "reemotion_iop_compiled_v1",
        "reemotion_iop_native_state_valid_v1",
        "reemotion_iop_instruction_cycles_v1"})
    CHECK(
        stub->getFunction(name)->hasFnAttribute(llvm::Attribute::AlwaysInline));
  REQUIRE(stub->getFunction("reemotion_stub_code_check_v1"));
  CHECK(stub->getFunction("reemotion_stub_code_check_v1")
            ->hasFnAttribute(llvm::Attribute::NoInline));
  REQUIRE(reemotion::aot::detail::bind_stub_template(
      *stub, output->getTargetTriple(), output->getDataLayout(), error));
  CHECK_FALSE(reemotion::aot::detail::bind_stub_template(
      *stub, output->getTargetTriple(), output->getDataLayout(), error));
}

TEST_CASE("Embedded C template retains the complete context layout") {
  llvm::LLVMContext output_context;
  auto output = parse(lower(fixture({0})), output_context);
  llvm::LLVMContext c;
  auto stub = reemotion::aot::detail::load_ee_stub(
      reemotion::aot::detail::embedded_ee_stub(), c, output->getDataLayout(),
      output->getTargetTriple());
  REQUIRE(stub);
  CHECK(stub->entry->getName() == "reemotion_lowering_template_v1");
  CHECK(stub->context_type->getName() == "struct.ReEmotionEeContextV1");
  auto *machine_layout =
      stub->module->getDataLayout().getStructLayout(stub->machine_type);
  CHECK(machine_layout->getSizeInBytes() == REEMOTION_MACHINE_BYTES);
  for (unsigned i = 0; i < 8; ++i)
    CHECK(machine_layout->getElementOffset(i) == i * 8);
  constexpr unsigned offsets[]{0,   4,   8,   12,  16,  20,  24,  32,  40,
                               48,  56,  64,  576, 584, 592, 600, 608, 612,
                               616, 624, 632, 640, 768, 772, 776, 784};
  auto *layout =
      stub->module->getDataLayout().getStructLayout(stub->context_type);
  REQUIRE(stub->context_type->getNumElements() == std::size(offsets));
  CHECK(layout->getSizeInBytes() == REEMOTION_EE_CONTEXT_BYTES);
  for (unsigned i = 0; i < std::size(offsets); ++i)
    CHECK(layout->getElementOffset(i) == offsets[i]);
  auto *gpr = llvm::cast<llvm::ArrayType>(
      stub->context_type->getElementType(reemotion::aot::detail::gpr));
  CHECK(gpr->getNumElements() == 32);
  CHECK(gpr->getElementType()->isIntegerTy(128));
  auto *fpr = llvm::cast<llvm::ArrayType>(
      stub->context_type->getElementType(reemotion::aot::detail::fpr));
  CHECK(fpr->getNumElements() == 32);
  CHECK(fpr->getElementType()->isIntegerTy(32));
  CHECK(stub->module->global_empty());
  auto *entry = output->getFunction("reemotion_lowered_m1");
  CHECK_FALSE(entry->hasFnAttribute(llvm::Attribute::OptimizeNone));
  CHECK(output->getFunction("reemotion_lowering_template_v1") == nullptr);
}

TEST_CASE("Malformed bitcode and incompatible templates report stub_module") {
  llvm::LLVMContext output_context;
  auto output = parse(lower(fixture({0})), output_context);
  const auto &layout = output->getDataLayout();
  const unsigned char garbage[]{1, 2, 3, 4, 5, 6, 7, 8};
  for (auto bytes : {std::span<const unsigned char>(garbage),
                     reemotion::aot::detail::embedded_ee_stub().first(8)}) {
    llvm::LLVMContext c;
    auto result = reemotion::aot::detail::load_ee_stub(
        bytes, c, layout, output->getTargetTriple());
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == LoweringErrorKind::stub_module);
    CHECK_FALSE(result.error().message.empty());
  }
  // Serialize structurally valid but incompatible templates through LLVM
  // itself.
  for (unsigned defect :
       {0U,  1U,  2U,  3U,  4U,  5U,  6U,  7U,  8U,  9U,  11U,
        12U, 14U, 15U, 16U, 17U, 18U, 20U, 21U, 23U, 24U, 25U}) {
    CAPTURE(defect);
    llvm::LLVMContext source_context;
    auto stub = reemotion::aot::detail::load_ee_stub(
        reemotion::aot::detail::embedded_ee_stub(), source_context, layout,
        output->getTargetTriple());
    REQUIRE_MESSAGE(stub, (stub ? "" : stub.error().message));
    stub->module->setTargetTriple(llvm::Triple());
    stub->module->setDataLayout("");
    switch (defect) {
    case 0:
      stub->module->setTargetTriple(llvm::Triple("aarch64-unknown-linux-gnu"));
      break;
    case 1:
      stub->module->setDataLayout("e-p:32:32");
      break;
    case 2:
      stub->entry->setName("incorrect_entry");
      break;
    case 3:
      stub->entry->setCallingConv(llvm::CallingConv::Fast);
      break;
    case 4:
      stub->context_type->setName("incorrect_context");
      break;
    case 5: {
      std::vector<llvm::Type *> fields(stub->context_type->element_begin(),
                                       stub->context_type->element_end());
      fields[reemotion::aot::detail::gpr] =
          llvm::ArrayType::get(llvm::Type::getInt128Ty(source_context), 31);
      stub->context_type->setBody(fields);
      break;
    }
    case 6: {
      std::vector<llvm::Type *> fields(stub->context_type->element_begin(),
                                       stub->context_type->element_end());
      fields[reemotion::aot::detail::fcsr] =
          llvm::Type::getInt64Ty(source_context);
      stub->context_type->setBody(fields);
      break;
    }
    case 7: {
      stub->entry->setName("old_entry");
      auto *ptr = llvm::PointerType::getUnqual(source_context);
      auto *function = llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getVoidTy(source_context),
                                  {ptr, ptr}, false),
          llvm::GlobalValue::ExternalLinkage, "reemotion_lowering_template_v1",
          *stub->module);
      llvm::ReturnInst::Create(
          source_context,
          llvm::BasicBlock::Create(source_context, "entry", function));
      break;
    }
    case 9:
      stub->read->setName("incorrect_read");
      break;
    case 11:
      for (auto *type : stub->module->getIdentifiedStructTypes())
        if (type->getName() == "struct.ReEmotionMemoryViewV1")
          type->setName("incorrect_view");
      break;
    case 12:
      stub->clone->setName("incorrect_clone");
      break;
    case 14:
      stub->clone->addParamAttr(0, llvm::Attribute::getWithStructRetType(
                                       source_context, stub->context_type));
      break;
    case 15:
      stub->clone->addFnAttr("target-cpu", "x86-64");
      break;
    case 16:
      stub->module->eraseNamedMetadata(
          stub->module->getNamedMetadata("reemotion.stub.template"));
      break;
    case 17:
      stub->machine_type->setName("incorrect_machine");
      break;
    case 18: {
      std::vector<llvm::Type *> fields(stub->machine_type->element_begin(),
                                       stub->machine_type->element_end());
      fields[2] = llvm::Type::getInt32Ty(source_context);
      stub->machine_type->setBody(fields);
      break;
    }
    case 20:
      stub->module->getFunction("reemotion_ee_clock_v2")
          ->setCallingConv(llvm::CallingConv::Fast);
      break;
    case 21:
      stub->entry->removeParamAttr(0, llvm::Attribute::Alignment);
      break;
    case 23:
      stub->module->getFunction("reemotion_stub_syscall_handoff_v1")
          ->setCallingConv(llvm::CallingConv::Fast);
      break;
    case 24:
      stub->module->getFunction("reemotion_cop1_env_enter_v1")->deleteBody();
      break;
    case 25:
      stub->module->getFunction("reemotion_stub_fp_save_v1")
          ->setName("incorrect_fp_adapter");
      break;
    case 8: {
      std::vector<llvm::Type *> fields(stub->context_type->element_begin(),
                                       stub->context_type->element_end());
      stub->context_type->setBody(fields, true);
      break;
    }
    }
    llvm::SmallVector<char, 0> bytes;
    llvm::raw_svector_ostream stream(bytes);
    llvm::WriteBitcodeToFile(*stub->module, stream);
    llvm::LLVMContext c;
    auto result = reemotion::aot::detail::load_ee_stub(
        {reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size()},
        c, layout, output->getTargetTriple());
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == LoweringErrorKind::stub_module);
  }
}

TEST_CASE("Repeated lowering owns independent template instances") {
  const auto first = fixture({0x24020001});
  auto second = fixture({0x24030002});
  second.id = 7;
  const auto before = lower(first);
  const auto other = lower(second);
  CHECK(other.find("@reemotion_lowered_m7(") != std::string::npos);
  CHECK(other.find("@reemotion_lowered_m1(") == std::string::npos);
  CHECK(lower(first) == before);
}

TEST_CASE("Unified Machine entry rejects invalid owners without CPU effects") {
  {
    const auto mode = LlvmOptimization::o3;
    auto object =
        reemotion::test::compile_object(fixture({0x24020001}), {mode});
    REQUIRE(object);
    auto bytes = link_single_object(*object);
    REQUIRE(bytes);
    // Raw none preserves memory helper definitions even in arithmetic snippets.
    auto package = runtime::load_host_package(
        *bytes,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
    REQUIRE(package->entry());
    CHECK_FALSE(package->has_profiling());
    CHECK(package->entry_signature() == 17);
    ReEmotionEeContextV1 context{};
    context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    context.state_features = 1;
    context.pc = 0x1000;
    context.gpr[2] = 99;
    const auto before = context;
    auto entry = package->entry();
    CHECK(entry(nullptr, &context) == 4);
    ReEmotionMachineV1 machine{};
    CHECK(entry(&machine, &context) == 4);
    TestMemoryView view{};
    machine.memory = &view;
    machine.reserved = 1;
    CHECK(entry(&machine, &context) == 4);
    CHECK(std::memcmp(&context, &before, sizeof(context)) == 0);
    machine.reserved = 0;
    machine.ee_next_boundary_fp8 = UINT64_MAX;
    CHECK(entry(&machine, &context) == 1);
    CHECK(context.gpr[2] == 1);
    CHECK(machine.ee_cost_fp8 == 9);
    CHECK(machine.ee_next_boundary_fp8 == UINT64_MAX);
  }
}

TEST_CASE("Native quota preserves exclusive boundaries and overflow recovery") {
  struct Clock {
    unsigned calls{};
    static std::uint32_t update(ReEmotionMachineV1 *machine) {
      ++static_cast<Clock *>(machine->clock_service)->calls;
      machine->ee_next_boundary_fp8 = UINT64_MAX;
      return 0;
    }
  };
  auto source = fixture({0x24020001});
  auto object = reemotion::test::compile_object(source, {LlvmOptimization::o3});
  REQUIRE(object);
  auto bytes = link_single_object(*object);
  REQUIRE(bytes);
  auto package = runtime::load_host_package(
      *bytes, {reemotion_mmio_read_v1, reemotion_mmio_write_v1, Clock::update});
  REQUIRE(package);
  for (unsigned kind = 0; kind < 3; ++kind) {
    Clock clock;
    TestMemoryView view{};
    ReEmotionMachineV1 machine{};
    machine.memory = &view;
    machine.clock_service = &clock;
    machine.ee_cost_fp8 = UINT64_MAX - 10 + kind;
    machine.ee_next_boundary_fp8 = UINT64_MAX;
    ReEmotionEeContextV1 context{};
    context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    context.state_features = 1;
    context.pc = 0x1000;
    context.gpr[2] = 99;
    CHECK(package->entry()(&machine, &context) == (kind ? 4 : 1));
    CHECK(machine.ee_cost_fp8 ==
          (kind == 2 ? UINT64_MAX - 8 : UINT64_MAX - 1 + kind));
    CHECK(clock.calls == (kind == 1 ? 1 : 0));
    CHECK(context.gpr[2] == 1);
    CHECK(context.pc == 0x1004);
    CHECK(context.control_flags == 0);
  }
}

TEST_CASE(
    "Native quota fast path preserves provider validation and committed cost") {
  struct Clock {
    unsigned calls{}, defect{};
    static uint32_t update(ReEmotionMachineV1 *m) {
      auto &self = *static_cast<Clock *>(m->clock_service);
      ++self.calls;
      if (self.defect == 1)
        return 0; // A successful provider must fund the boundary.
      if (self.defect == 2)
        return 4;
      m->ee_next_boundary_fp8 = m->ee_cost_fp8 + 1000;
      if (self.defect == 3)
        m->memory = nullptr;
      if (self.defect == 4)
        m->memory->ram = nullptr;
      if (self.defect == 5)
        ++m->memory->mapping->identity;
      if (self.defect == 6)
        m->memory->reserved = 1;
      if (self.defect == 7)
        ++m->memory->protected_count;
      return 0;
    }
  };
  auto object = reemotion::test::compile_object(fixture({0x24020001}),
                                                {LlvmOptimization::o3});
  REQUIRE(object);
  auto bytes = link_single_object(*object);
  REQUIRE(bytes);
  auto package = runtime::load_host_package(
      *bytes, {reemotion_mmio_read_v1, reemotion_mmio_write_v1, Clock::update});
  REQUIRE(package);
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  for (bool exhausted : {false, true})
    for (unsigned defect = 0; defect < 8; ++defect) {
      INFO(exhausted, defect);
      Clock clock{0, defect};
      TestMemoryView view{ram.data()};
      ReEmotionMachineV1 machine{};
      machine.memory = &view;
      machine.clock_service = &clock;
      machine.ee_cost_fp8 = 7;
      machine.ee_next_boundary_fp8 = exhausted ? 16 : 17;
      ReEmotionEeContextV1 context{};
      context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      context.state_features = 1;
      context.pc = 0x1000;
      context.gpr[2] = (ReEmotionB128(0x123456789abcdef0ULL) << 64) | 99;
      CHECK(package->entry()(&machine, &context) ==
            (exhausted && defect ? 4 : 1));
      CHECK(machine.ee_cost_fp8 == 16);
      CHECK(clock.calls == unsigned(exhausted));
      CHECK(context.gpr[2] ==
            ((ReEmotionB128(0x123456789abcdef0ULL) << 64) | 1));
      CHECK(context.pc == 0x1004);
      CHECK(context.control_flags == 0);
    }
}

TEST_CASE(
    "EE quota cold boundary survives text and production ThinLTO pipelines") {
  const auto source = fixture({0x24020001});
  auto check = [](const std::string &text) {
    llvm::LLVMContext c;
    auto m = parse(text, c);
    bool found = false;
    for (auto &f : *m)
      if (!f.isDeclaration() &&
          f.getName().starts_with("reemotion_stub_consume_boundary_v1")) {
        found = true;
        CHECK(f.hasFnAttribute(llvm::Attribute::Cold));
        CHECK(f.hasFnAttribute(llvm::Attribute::NoInline));
        unsigned calls = 0;
        for (auto &i : llvm::instructions(f))
          if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
            if (auto *callee = call->getCalledFunction();
                callee && callee->getName() == "reemotion_ee_clock_v2")
              ++calls;
        CHECK(calls == 1);
      }
    return found;
  };
  for (auto mode : {LlvmOptimization::o2, LlvmOptimization::o3}) {
    auto text = lower_module_to_llvm(source, {mode});
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    CHECK(check(*text));
  }
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    LoweringOptions options{LlvmOptimization::o3};
    options.target = target;
    options.threads = 1;
    auto units = compile_module_to_thinlto_llvm(source, options);
    REQUIRE_MESSAGE(units, (units ? "" : units.error().message));
    unsigned owners = 0;
    for (const auto &unit : *units)
      owners += check(unit);
    CHECK(owners == 1);
  }
}

TEST_CASE("Quota template keeps a conditional Runtime call after O3") {
  llvm::LLVMContext target_context;
  auto target = parse(lower(fixture({0})), target_context);
  llvm::LLVMContext context;
  auto seed = reemotion::aot::detail::load_ee_stub(
      reemotion::aot::detail::embedded_ee_stub(), context,
      target->getDataLayout(), target->getTargetTriple());
  REQUIRE(seed);
  llvm::LoopAnalysisManager loops;
  llvm::FunctionAnalysisManager functions;
  llvm::CGSCCAnalysisManager calls;
  llvm::ModuleAnalysisManager modules;
  llvm::PassBuilder passes;
  passes.registerLoopAnalyses(loops);
  passes.registerFunctionAnalyses(functions);
  passes.registerCGSCCAnalyses(calls);
  passes.registerModuleAnalyses(modules);
  passes.crossRegisterProxies(loops, functions, calls, modules);
  auto pipeline =
      passes.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O3);
  pipeline.run(*seed->module, modules);
  CHECK_FALSE(llvm::verifyModule(*seed->module));
  auto *helper = seed->module->getFunction("reemotion_stub_consume_v1");
  REQUIRE(helper);
  unsigned runtime_calls = 0, conditions = 0;
  for (auto &block : *helper)
    for (auto &instruction : block) {
      if (auto *branch = llvm::dyn_cast<llvm::BranchInst>(&instruction))
        conditions += branch->isConditional();
      if (auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction))
        if (call->getCalledFunction()->getName() == "reemotion_ee_clock_v2") {
          ++runtime_calls;
          CHECK(call->getArgOperand(0) == helper->getArg(0));
          CHECK(call->getParent() != &helper->getEntryBlock());
          CHECK_FALSE(call->onlyReadsMemory());
        }
    }
  CHECK(runtime_calls == 1);
  CHECK(conditions >= 2);
}

TEST_CASE(
    "EE quota side exits charge only committed prefixes and captured slots") {
  struct Clock {
    unsigned calls{}, status{};
    static uint32_t update(ReEmotionMachineV1 *machine) {
      auto &self = *static_cast<Clock *>(machine->clock_service);
      ++self.calls;
      if (!self.status)
        machine->ee_next_boundary_fp8 = UINT64_MAX;
      return self.status;
    }
  };
  const auto mode = LlvmOptimization::o3;
  for (bool slot : {false, true}) {
    auto source = slot ? fixture({0x10000002, 0x8c020001, 0, 0x24020007})
                       : fixture({0x24020001, 0x8c030001});
    auto object = reemotion::test::compile_object(source, {mode});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, Clock::update});
    REQUIRE(package);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                source.image.bytes.size());
    TestMemoryView view{ram.data(), nullptr, nullptr, 0, 0};
    for (unsigned status : {0U, 4U})
      for (unsigned engine : {0U, 1U, 2U}) {
        Clock clock{0, status};
        ReEmotionMachineV1 machine{&view, nullptr, 0, 1, &clock, 0, nullptr, 0};
        ReEmotionEeContextV1 state{};
        state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
        state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
        state.state_features = 1;
        state.pc = 0x1000;
        unsigned reason;
        if (engine == 2)
          reason = package->entry()(&machine, &state);
        else {
          interpreter::Environment environment;
          environment.memory = &view;
          environment.mmio = {nullptr, nullptr, Clock::update};
          environment.machine = &machine;
          auto outcome =
              engine == 0 ? interpreter::execute(*program, state, environment)
                          : interpreter::execute_memory(package->guest_image(),
                                                        state, environment);
          REQUIRE(outcome);
          reason = static_cast<unsigned>(outcome->reason);
          CHECK(outcome->retired == 1);
        }
        CHECK(reason == (status ? 4 : 2));
        CHECK(clock.calls == 1);
        CHECK(machine.ee_cost_fp8 == (slot ? 11 : 9));
        CHECK(state.pc == 0x1004);
        CHECK(state.control_flags == (slot ? 3 : 0));
        CHECK(state.captured_target == (slot ? 0x100c : 0));
        CHECK(state.gpr[2] == (slot ? 0 : 1));
      }
  }
}

TEST_CASE(
    "Native to IR quota handoff preserves cumulative cost and full targets") {
  const auto source = fixture({0x00800008, 0x24420001, 0x24020063, 0x24420001});
  auto program = interpreter::prepare(source);
  REQUIRE(program);
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
              source.image.bytes.size());
  TestMemoryView view{ram.data(), nullptr, nullptr, 0, 0};
  {
    const auto mode = LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(source, {mode});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    ReEmotionEeContextV1 state{};
    state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    state.state_features = 1;
    state.pc = 0x1000;
    state.gpr[4] = 0x100c;
    auto reference = state;
    ReEmotionMachineV1 machine{&view,   nullptr, 0,       UINT64_MAX,
                               nullptr, 0,       nullptr, 0};
    interpreter::Environment environment;
    environment.memory = &view;
    environment.mmio = {nullptr, nullptr, test_clock_v2};
    environment.machine = &machine;
    CHECK(package->entry()(&machine, &state) == 1);
    CHECK(machine.ee_cost_fp8 == 18);
    CHECK(state.control_flags == 6);
    CHECK(state.captured_target == 0x100c);
    interpreter::RunOptions run;
    run.return_pc = 0x1010;
    auto continuation = interpreter::execute_memory(package->guest_image(),
                                                    state, environment, run);
    REQUIRE(continuation);
    CHECK(continuation->retired == 1);
    CHECK(machine.ee_cost_fp8 == 27);
    CHECK(state.gpr[2] == 2);
    CHECK(state.pc == 0x1010);
    machine.ee_cost_fp8 = 0;
    auto interpreted = interpreter::execute(*program, reference, environment);
    REQUIRE(interpreted);
    CHECK(interpreted->retired == 3);
    CHECK(machine.ee_cost_fp8 == 27);
    CHECK(std::memcmp(&state, &reference, sizeof(state)) == 0);
  }
}

TEST_CASE(
    "LLVM lowering has a fixed host target and owned initialization metadata") {
  auto source = fixture({0x3c068000, 0x24c68000});
  source.image.regions[0].memory_size += 16384;
  {
    const auto opt = LlvmOptimization::o3;
    llvm::LLVMContext c;
    auto m = parse(lower(source, opt), c);
    CHECK(m->getTargetTriple().str() == "x86_64-unknown-linux-gnu");
    CHECK_FALSE(m->getDataLayoutStr().empty());
    auto *f = m->getFunction("reemotion_lowered_m1");
    REQUIRE(f);
    CHECK(f->arg_size() == 2);
    CHECK(m->getFunction("reemotion_ee_clock_v2") != nullptr);
    CHECK(f->getReturnType()->isIntegerTy(32));
    CHECK(f->getFnAttribute("target-cpu").getValueAsString() == "x86-64");
    CHECK(f->getFnAttribute("target-features").getValueAsString() ==
          "+avx2,-fma");
    auto *bytes = m->getGlobalVariable("reemotion_image_m1");
    REQUIRE(bytes);
    CHECK(bytes->isConstant());
    CHECK(bytes->getInitializer()->getType()->getArrayNumElements() == 8);
    auto *regions = m->getNamedMetadata("reemotion.regions");
    REQUIRE(regions);
    CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
              regions->getOperand(0)->getOperand(1))
              ->getZExtValue() == 16392);
    CHECK(m->getNamedMetadata("reemotion.instructions")->getNumOperands() == 2);
  }
}

TEST_CASE("Every scalar opcode lowers and verifies with O3") {
  constexpr std::uint32_t words[]{
      0x3c028000, 0x24838000, 0x34c5ffff, 0x8d07fffc, 0x31491234,
      0x116c0003, 0x000e6fc0, 0xa20f0004, 0x8251ffff, 0x1674ffff,
      0x03e00008, 0x02d7a825, 0x0c040000};
  for (auto word : words) {
    const auto opt = LlvmOptimization::o3;
    llvm::LLVMContext c;
    auto m = parse(lower(fixture({word, 0}), opt), c);
    CHECK(m->getNamedMetadata("reemotion.instructions")->getNumOperands() == 2);
  }
}

TEST_CASE("Native entry guards the module PC and straight-line instructions "
          "share a region") {
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x3c020001, 0x24420004, 0x34430007, 0})), c);
  auto &entry = block(*m, "normal_entry");
  auto *choose = llvm::dyn_cast<llvm::BranchInst>(entry.getTerminator());
  REQUIRE(choose);
  REQUIRE(choose->isConditional());
  REQUIRE(named_call(entry, "reemotion_stub_mapping_guard_v1"));
  auto *guard =
      named_call(m->getFunction("reemotion_lowered_m1")->getEntryBlock(),
                 "reemotion_stub_entry_v1");
  REQUIRE(guard);
  auto *entry_pc = llvm::dyn_cast<llvm::CallInst>(guard->getArgOperand(3));
  REQUIRE(entry_pc);
  CHECK(entry_pc->getCalledFunction()->getName() ==
        "reemotion_stub_entry_pc_v1");
  CHECK(number(entry_pc->getArgOperand(3)) == 1);
  CHECK(number(guard->getArgOperand(4)) == 0);
  auto &accepted = *choose->getSuccessor(0);
  auto *dispatch = llvm::dyn_cast<llvm::SwitchInst>(accepted.getTerminator());
  REQUIRE(dispatch);
  REQUIRE(dispatch->getNumCases() == 1);
  CHECK(dispatch->case_begin()->getCaseValue()->getZExtValue() == 0x1000);
  auto &region = *dispatch->case_begin()->getCaseSuccessor();
  CHECK(region.getName() == "pc_00001000");
  CHECK(stored(region, 0x40 + 2 * 16) != nullptr);
  CHECK(stored(region, 0x40 + 3 * 16) != nullptr);
  CHECK(stored(region, 8) ==
        nullptr); // Publish PC only at an observation/exit.
  CHECK(llvm::cast<llvm::BranchInst>(after_quota(region).getTerminator())
            ->getSuccessor(0)
            ->getName() == "dispatch_00001010");
  auto &rejected = block(*m, "entry_rejected");
  CHECK(llvm::cast<llvm::ReturnInst>(rejected.getTerminator())
            ->getReturnValue() == guard);
  auto *entries = m->getNamedMetadata("reemotion.native_entries");
  REQUIRE(entries);
  REQUIRE(entries->getNumOperands() == 1);
  CHECK(number(llvm::mdconst::extract<llvm::ConstantInt>(
            entries->getOperand(0)->getOperand(0))) == 0x1000);
  for (auto &bb : *m->getFunction("reemotion_lowered_m1")) {
    if (&bb != &accepted)
      CHECK_FALSE(llvm::isa<llvm::SwitchInst>(bb.getTerminator()));
    CHECK(bb.getName() != "pc_00001004");
    CHECK(bb.getName() != "pc_00001008");
    CHECK(bb.getName() != "pc_0000100c");
  }
  CHECK(m->getNamedMetadata("reemotion.instructions")->getNumOperands() == 4);
}

TEST_CASE(
    "Memory boundaries publish their instruction PC within a combined region") {
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x24020001, 0x8c820000, 0x24430002})), c);
  auto &region = block(*m, "pc_00001000");
  REQUIRE(call(region));
  CHECK(number(stored(block(*m, "access_not_started"), 8)) == 0x1004);
  CHECK(stored(region, 0x40 + 2 * 16) != nullptr);
  auto &completed = block(*m, "access_completed");
  CHECK(stored(completed, 0x40 + 3 * 16) != nullptr);
  CHECK(stored(completed, 8) == nullptr);
  CHECK(llvm::cast<llvm::BranchInst>(after_quota(completed).getTerminator())
            ->getSuccessor(0)
            ->getName() == "dispatch_0000100c");
}

TEST_CASE("Word operations use wrapping i32 and preserve the high half") {
  llvm::LLVMContext c;
  auto m = parse(
      lower(fixture({0x24838000, 0x00051fc0, 0x3483ffff, 0x00851825})), c);
  auto &add = block(*m, "pc_00001000");
  bool add32 = false, extend = false, high = false;
  for (auto &i : InstructionPath(add)) {
    if (auto *op = llvm::dyn_cast<llvm::BinaryOperator>(&i)) {
      CHECK_FALSE(op->hasNoSignedWrap());
      CHECK_FALSE(op->hasNoUnsignedWrap());
      if (op->getOpcode() == llvm::Instruction::Add) {
        add32 = op->getType()->isIntegerTy(32);
        CHECK(
            llvm::cast<llvm::ConstantInt>(op->getOperand(1))->getSExtValue() ==
            -32768);
      }
      if (op->getOpcode() == llvm::Instruction::And &&
          op->getType()->isIntegerTy(128))
        high = llvm::cast<llvm::ConstantInt>(op->getOperand(1))->getValue() ==
               llvm::APInt::getHighBitsSet(128, 64);
    }
    if (auto *e = llvm::dyn_cast<llvm::SExtInst>(&i))
      extend =
          e->getSrcTy()->isIntegerTy(32) && e->getDestTy()->isIntegerTy(64);
  }
  CHECK(add32);
  CHECK(extend);
  CHECK(high);
  auto &shift = add;
  bool shift31 = false;
  for (auto &i : InstructionPath(shift))
    if (auto *op = llvm::dyn_cast<llvm::BinaryOperator>(&i))
      if (op->getOpcode() == llvm::Instruction::Shl)
        shift31 =
            op->getType()->isIntegerTy(32) && number(op->getOperand(1)) == 31;
  CHECK(shift31);
  unsigned low64 = 0;
  for (auto &i : InstructionPath(add))
    if (auto *op = llvm::dyn_cast<llvm::BinaryOperator>(&i))
      if (op->getOpcode() == llvm::Instruction::Or &&
          op->getType()->isIntegerTy(64))
        ++low64;
  CHECK(low64 == 2);
}

TEST_CASE("LUI sign extends its word and r0 never has a mutable slot") {
  const auto text = lower(fixture({0x3c028000, 0x24000001, 0x8c800000}));
  llvm::LLVMContext c;
  auto m = parse(text, c);
  CHECK(text.find("gpr_slot_0") == std::string::npos);
  auto &lui = block(*m, "pc_00001000");
  bool sign = false;
  for (auto &i : InstructionPath(lui))
    if (auto *op = llvm::dyn_cast<llvm::BinaryOperator>(&i))
      if (op->getOpcode() == llvm::Instruction::Or &&
          op->getType()->isIntegerTy(128))
        sign = llvm::cast<llvm::ConstantInt>(op->getOperand(1))->getValue() ==
               llvm::APInt(128, 0xffffffff80000000ULL);
  CHECK(sign);
  for (auto &bb : *m->getFunction("reemotion_lowered_m1"))
    for (auto &i : bb) {
      if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i))
        CHECK_FALSE(context_offset(load->getPointerOperand(), 0x40));
      if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
        if (context_offset(store->getPointerOperand(), 0x40))
          CHECK(number(store->getValueOperand()) == 0);
    }
  REQUIRE(call(lui)); // LW to r0 still observes memory.
}

TEST_CASE("Branch conditions are captured before inline delay slot writes") {
  for (auto word : {0x10220002U, 0x14220002U}) {
    llvm::LLVMContext c;
    auto m = parse(lower(fixture({word, 0x24010007, 0, 0})), c);
    auto &original = block(*m, "pc_00001000");
    auto *jump =
        llvm::dyn_cast<llvm::BranchInst>(after_quota(original).getTerminator());
    REQUIRE(jump);
    REQUIRE(jump->isConditional());
    auto *compare = llvm::dyn_cast<llvm::ICmpInst>(jump->getCondition());
    REQUIRE(compare);
    CHECK(compare->getParent() == &original);
    CHECK(compare->getOperand(0)->getType()->isIntegerTy(64));
    CHECK(compare->getPredicate() == (word == 0x10220002U
                                          ? llvm::CmpInst::ICMP_EQ
                                          : llvm::CmpInst::ICMP_NE));
    for (auto &i : InstructionPath(original))
      if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
        if (context_offset(store->getPointerOperand(), 0x50))
          CHECK(llvm::DominatorTree(*original.getParent())
                    .dominates(compare, store));
    CHECK(jump->getSuccessor(0)->getName() == "pc_0000100c");
    CHECK(jump->getSuccessor(1)->getName() == "pc_00001008");
  }
}

TEST_CASE("JAL writes PC plus eight before its slot including 32 bit wrap") {
  // At fffffff8, both the slot and return address fit the source-image
  // contract.
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x0c000000, 0x27e20000}, 0xfffffff8)), c);
  auto *function = m->getFunction("reemotion_lowered_m1");
  llvm::DominatorTree dominance(*function);
  llvm::StoreInst *link_store = nullptr;
  bool wrapped_target = false, slot_reads_link = false;
  for (auto &bb : *function) {
    for (auto &i : bb)
      if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
        if (context_offset(store->getPointerOperand(), 0x40 + 31 * 16))
          link_store = store;
    if (auto *branch = llvm::dyn_cast<llvm::BranchInst>(bb.getTerminator()))
      if (branch->isUnconditional() &&
          branch->getSuccessor(0)->getName() == "dispatch_f0000000")
        wrapped_target = true;
  }
  REQUIRE(link_store);
  for (auto &bb : *function)
    for (auto &i : bb)
      if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i))
        if (context_offset(load->getPointerOperand(), 0x40 + 31 * 16) &&
            dominance.dominates(link_store, load))
          slot_reads_link = true;
  CHECK(wrapped_target);
  CHECK(slot_reads_link);
  auto m2 = parse(lower(fixture({0x0c000404, 0x27e20000, 0, 0, 0})), c);
  auto *link = llvm::dyn_cast_or_null<llvm::BinaryOperator>(
      stored(block(*m2, "pc_00001000"), 0x40 + 31 * 16));
  REQUIRE(link);
  CHECK(number(link->getOperand(1)) == 0x1008);
}

TEST_CASE("JR captures full target before its slot and dispatches unknown "
          "destinations") {
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x00200008, 0x24010000, 0})), c);
  auto &original = block(*m, "pc_00001000");
  auto &dispatcher =
      *llvm::cast<llvm::BranchInst>(after_quota(original).getTerminator())
           ->getSuccessor(0);
  auto *select =
      llvm::dyn_cast<llvm::SwitchInst>(after_quota(dispatcher).getTerminator());
  REQUIRE(select);
  auto *target = llvm::dyn_cast<llvm::PHINode>(select->getCondition());
  REQUIRE(target);
  REQUIRE(target->getNumIncomingValues() == 1);
  auto &missing = *select->getDefaultDest();
  CHECK(stored(missing, 0x18) == target);
  auto *captured = llvm::cast<llvm::Instruction>(target->getIncomingValue(0));
  CHECK(captured->getType()->isIntegerTy(64));
  CHECK(captured->getParent() == &original);
  for (auto &i : InstructionPath(original))
    if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
      if (context_offset(store->getPointerOperand(), 0x50))
        CHECK(llvm::DominatorTree(*original.getParent())
                  .dominates(captured, store));
  CHECK(number(stored(missing, 0x0c)) == 6);
  CHECK(number(stored(missing, 0x10)) == 0);
  CHECK(number(llvm::cast<llvm::ReturnInst>(missing.getTerminator())
                   ->getReturnValue()) == 1);
}

TEST_CASE(
    "JR resolves only known JAL continuations using complete link values") {
  for (auto base : {0x1000U, 0x80001000U}) {
    llvm::LLVMContext c;
    // JAL callee; slot; continuation; idle loop; slot; padding; callee JR;
    // slot.
    auto m = parse(lower(fixture({0x0c000406, 0, 0x24020001, 0x1000ffff, 0, 0,
                                  0x03e00008, 0x241f0007},
                                 base)),
                   c);
    llvm::SwitchInst *dispatch = nullptr;
    for (auto &bb : *m->getFunction("reemotion_lowered_m1"))
      if (auto *select = llvm::dyn_cast<llvm::SwitchInst>(bb.getTerminator()))
        dispatch = select;
    REQUIRE(dispatch);
    CHECK(dispatch->getCondition()->getType()->isIntegerTy(64));
    REQUIRE(dispatch->getNumCases() == 1);
    const auto expected = static_cast<std::uint64_t>(
        static_cast<std::int64_t>(static_cast<std::int32_t>(base + 8)));
    CHECK(dispatch->case_begin()->getCaseValue()->getZExtValue() == expected);
    CHECK(stored(*dispatch->getDefaultDest(), 0x18) ==
          dispatch->getCondition());
    auto *target = llvm::dyn_cast<llvm::PHINode>(dispatch->getCondition());
    REQUIRE(target);
    REQUIRE(target->getNumIncomingValues() == 1);
    auto *captured = llvm::cast<llvm::Instruction>(target->getIncomingValue(0));
    llvm::StoreInst *overwrite = nullptr;
    auto *function = m->getFunction("reemotion_lowered_m1");
    llvm::DominatorTree dominance(*function);
    for (auto &bb : *function)
      for (auto &i : bb)
        if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
          if (context_offset(store->getPointerOperand(), 0x40 + 31 * 16) &&
              dominance.dominates(captured, store))
            overwrite = store;
    REQUIRE(overwrite);
    CHECK(dominance.dominates(captured, overwrite));
  }
}

TEST_CASE("One entry clone carries local guest state across blocks and loops") {
  const auto source = fixture({0x24c60001, 0x14c0fffe, 0});
  {
    const auto opt = LlvmOptimization::o3;
    llvm::LLVMContext c;
    auto m = parse(lower(source, opt), c);
    for (auto &bb : *m->getFunction("reemotion_lowered_m1"))
      for (auto &i : bb) {
        if (auto *slot = llvm::dyn_cast<llvm::AllocaInst>(&i)) {
          CHECK(slot->getParent() ==
                &m->getFunction("reemotion_lowered_m1")->getEntryBlock());
          CHECK_FALSE(slot->getName().starts_with("gpr_slot_"));
        }
      }
  }
}

TEST_CASE("Memory failure paths publish precise positions without success "
          "housekeeping") {
  for (auto word : {0x8c820004U, 0x8082ffffU, 0xa0820050U}) {
    llvm::LLVMContext c;
    auto m = parse(lower(fixture({word})), c);
    auto &bb = block(*m, "pc_00001000");
    auto *access = call(bb);
    REQUIRE(access);
    CHECK(access->getArgOperand(1)->getType()->isPointerTy());
    CHECK(access->getArgOperand(3)->getType()->isIntegerTy(64));
    CHECK(number(access->getArgOperand(4)) == (word == 0x8c820004U ? 4 : 1));
    CHECK_FALSE(access->onlyReadsMemory());
    CHECK_FALSE(access->doesNotAccessMemory());
    CHECK_FALSE(access->hasFnAttr(llvm::Attribute::Speculatable));
    CHECK_FALSE(named_call(bb, "reemotion_stub_position_v1"));
    unsigned saves = 0;
    for (auto &i : InstructionPath(bb)) {
      if (&i == access)
        break;
      if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&i))
        for (unsigned r = 0; r < 32; ++r)
          if (context_offset(store->getPointerOperand(), 0x40 + 16 * r))
            ++saves;
    }
    CHECK(saves == 0);
    CHECK_FALSE(named_call(bb, "reemotion_stub_zero_v1"));
    auto &completed = block(*m, "access_completed");
    unsigned reloads = 0;
    for (auto &i : InstructionPath(completed))
      if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i))
        for (unsigned r = 1; r < 32; ++r)
          if (context_offset(load->getPointerOperand(), 0x40 + 16 * r))
            ++reloads;
    CHECK(reloads ==
          (word == 0xa0820050U ? 0 : 1)); // Load destination high half only.
    bool extension = false;
    for (auto &i : InstructionPath(completed))
      if (auto *e = llvm::dyn_cast<llvm::SExtInst>(&i))
        extension = e->getSrcTy()->isIntegerTy(word == 0x8c820004U ? 32 : 8) &&
                    e->getDestTy()->isIntegerTy(64);
    CHECK(extension == (word != 0xa0820050U));
    auto &failed = block(*m, "access_not_started");
    CHECK(llvm::isa<llvm::ReturnInst>(failed.getTerminator()));
    REQUIRE(named_call(failed, "sync_context"));
    CHECK(number(stored(failed, 8)) == 0x1000);
    CHECK(number(stored(failed, 0x0c)) == 0);
    for (auto &i : failed) {
      CHECK_FALSE(llvm::isa<llvm::StoreInst>(i));
    }
    CHECK(llvm::cast<llvm::ReturnInst>(failed.getTerminator())
              ->getReturnValue() ==
          named_call(failed, "reemotion_stub_memory_status_v1"));
  }
}

TEST_CASE(
    "Memory results merge into local registers without a CPU state handoff") {
  // LW r2, 4(r4); OR r3, r1, r2. Only the load writes a local GPR.
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x8c820004, 0x00221825})), c);
  auto &access = block(*m, "pc_00001000");
  REQUIRE(call(access));
  auto &completed = block(*m, "access_completed");
  auto *result = stored(completed, 0x40 + 2 * 16);
  auto *merge = llvm::dyn_cast_or_null<llvm::BinaryOperator>(result);
  REQUIRE(merge);
  REQUIRE(merge->getOpcode() == llvm::Instruction::Or);
  auto *high = llvm::dyn_cast<llvm::BinaryOperator>(merge->getOperand(0));
  REQUIRE(high);
  auto *destination = llvm::dyn_cast<llvm::LoadInst>(high->getOperand(0));
  REQUIRE(destination);
  CHECK(destination->getParent() == &completed);
  CHECK(context_offset(destination->getPointerOperand(), 0x40 + 2 * 16));
  CHECK_FALSE(
      named_call(completed, "reemotion_stub_zero_v1")); // entry/exit own r0
  auto &next = completed;
  std::set<unsigned> reads;
  for (auto &i : InstructionPath(next))
    if (auto *load = llvm::dyn_cast<llvm::LoadInst>(&i))
      for (unsigned r = 1; r <= 3; ++r)
        if (context_offset(load->getPointerOperand(), 0x40 + r * 16))
          reads.insert(r);
  CHECK(reads == std::set<unsigned>{1, 2, 3});
  auto *select =
      llvm::cast<llvm::BranchInst>(call(access)->getParent()->getTerminator());
  REQUIRE(select->isConditional());
  CHECK(select->getSuccessor(0) == &completed);
  CHECK(select->getSuccessor(1) == &block(*m, "access_not_started"));
}

TEST_CASE("Memory in a delay slot preserves the captured control tuple") {
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x10220000, 0x8c820000, 0, 0})), c);
  auto &slot = block(*m, "pc_00001000");
  REQUIRE(call(slot));
  auto &failed = block(*m, "access_not_started");
  CHECK(number(stored(failed, 8)) == 0x1004);
  CHECK(number(stored(failed, 0x0c)) == 3);
  CHECK(number(stored(failed, 0x10)) == 0x1000);
  REQUIRE(stored(failed, 0x18));
  CHECK(llvm::DominatorTree(*slot.getParent())
            .dominates(llvm::cast<llvm::Instruction>(stored(failed, 0x18)),
                       call(slot)));
  auto *standalone = call(block(*m, "pc_00001004"));
  REQUIRE(standalone);
  auto *standalone_failure =
      llvm::cast<llvm::BranchInst>(standalone->getParent()->getTerminator())
          ->getSuccessor(1);
  CHECK(number(stored(*standalone_failure, 0x0c)) == 0);
  auto jr = parse(lower(fixture({0x03e00008, 0xa0820000})), c);
  CHECK(number(stored(block(*jr, "access_not_started"), 0x0c)) == 7);
}

TEST_CASE(
    "Lowering uses source PCs and rejects unsupported source/control shapes") {
  auto source = fixture({0x24020001, 0});
  // Deliberately use separate records to permute storage independently of PC.
  source.blocks = {{1, 0, 1, 0x1000, 0, 1}, {2, 1, 1, 0x1004, 0, 1}};
  // Directory order is not execution order; instructions and owning blocks move
  // together.
  std::swap(source.instructions[0], source.instructions[1]);
  std::swap(source.blocks[0], source.blocks[1]);
  source.blocks[0].first_instruction = 0;
  source.blocks[1].first_instruction = 1;
  llvm::LLVMContext c;
  auto m = parse(lower(source), c);
  CHECK(llvm::cast<llvm::BranchInst>(
            after_quota(block(*m, "pc_00001000")).getTerminator())
            ->getSuccessor(0)
            ->getName() == "pc_00001004");
  CHECK(llvm::cast<llvm::BranchInst>(
            after_quota(block(*m, "pc_00001004")).getTerminator())
            ->getSuccessor(0)
            ->getName() == "dispatch_00001008");
  auto bad = source;
  bad.instructions[0].cost_key = 99;
  auto result = lower_module_to_llvm(bad);
  REQUIRE_FALSE(result);
  CHECK(result.error().kind == LoweringErrorKind::invalid_ir);
  auto nested = fixture({0x10000001, 0x10000000, 0});
  result = lower_module_to_llvm(nested);
  REQUIRE_FALSE(result);
  CHECK(result.error().guest_pc == 0x1004);
  CHECK(result.error().kind == LoweringErrorKind::unsupported);
  auto missing_slot = fixture({0x10000001, 0});
  missing_slot.instructions.pop_back();
  missing_slot.blocks.pop_back();
  missing_slot.source_spans.pop_back();
  REQUIRE(ir::verify_module(missing_slot));
  const auto missing = lower_module_to_llvm(missing_slot);
  REQUIRE_FALSE(missing);
  CHECK(missing.error().kind == LoweringErrorKind::unsupported);
  CHECK(missing.error().guest_pc == 0x1004);
  CHECK_FALSE(lower_module_to_llvm(ir::Module{}));
  CHECK_FALSE(
      lower_module_to_llvm(source, {static_cast<LlvmOptimization>(99)}));
  ir::ProfileBindings wrong;
  wrong.semantic_profile_id = 99;
  CHECK_FALSE(lower_module_to_llvm(source, {}, wrong));
}

TEST_CASE("Real PS2DEV serial module lowers independently and retains the full "
          "inventory") {
  const auto *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE_MESSAGE((path && *path), "REEMOTION_TEST_ELF is required");
  const auto elf = read_ps2_elf(path);
  REQUIRE(elf);
  auto lifted = ir::lift_elf(*elf);
  REQUIRE(lifted);
  const auto bytes = ir::serialize_module(*lifted);
  REQUIRE(bytes);
  lifted = ir::Module{};
  auto source = ir::parse_module(*bytes);
  REQUIRE(source);
  {
    const auto opt = LlvmOptimization::o3;
    const auto text = lower(*source, opt);
    llvm::LLVMContext c;
    auto m = parse(text, c);
    CHECK(text.find("Hello ReEmotion!") != std::string::npos);
    CHECK(m->getNamedMetadata("reemotion.instructions")->getNumOperands() ==
          source->instructions.size());
    std::set<std::uint32_t> ops;
    for (auto *record :
         m->getNamedMetadata("reemotion.instructions")->operands())
      ops.insert(static_cast<std::uint32_t>(
          llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(1))
              ->getZExtValue()));
    CHECK(ops.size() == 14);
  }
}

TEST_CASE("COP1 canonical records have verified native lowering") {
  for (auto word :
       {0x46041880U, 0x46040084U, 0x4604181eU, 0x468018a0U, 0x45030000U}) {
    const auto source = fixture({word, 0});
    REQUIRE(ir::verify_module(source));
    const auto result = lower_module_to_llvm(source);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    llvm::LLVMContext context;
    parse(*result, context);
  }
}

TEST_CASE(
    "SYSCALL transport saves shared context and passes code20 separately") {
  auto source =
      fixture({(0x54321U << 6) | 0xcU, 0x00403025}); // syscall; OR r6,r2,r0
  llvm::LLVMContext c;
  auto module = parse(lower(source), c);
  auto *entry = module->getFunction("reemotion_lowered_m1");
  REQUIRE(entry);
  CHECK(entry->arg_size() == 2);
  bool transport = false;
  for (auto &bb : *entry)
    for (auto &inst : bb)
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&inst))
        if (call->getCalledFunction()->getName() ==
            "reemotion_stub_syscall_handoff_v1") {
          transport = true;
          CHECK(call->arg_size() == 5);
          CHECK(call->getArgOperand(0) == entry->getArg(0));
          CHECK(call->getArgOperand(1)->getName() == "context");
          CHECK(call->getArgOperand(2) == entry->getArg(1));
          CHECK(number(call->getArgOperand(3)) == 0x54321);
          CHECK(call->getArgOperand(4)->getName() == "service_reply");
        }
  CHECK(transport);
  auto *helper = module->getFunction("reemotion_stub_syscall_handoff_v1");
  REQUIRE(helper);
  bool published = false, reloaded = false, provided = false;
  for (auto &bb : *helper)
    for (auto &inst : bb)
      if (auto *c = llvm::dyn_cast<llvm::CallInst>(&inst)) {
        if (!c->getCalledFunction())
          continue;
        const auto name = c->getCalledFunction()->getName();
        // Publication and reload may be calls or aggregate-copy intrinsics.
        published |= name == "sync_context" || name.starts_with("llvm.memcpy");
        reloaded |= name == "clone_context" || name.starts_with("llvm.memcpy");
        if (name == "reemotion_stub_syscall_v2" ||
            name == "reemotion_ee_syscall_v2") {
          provided = true;
          CHECK(c->arg_size() == 4);
        }
      }
  CHECK(published);
  CHECK(reloaded);
  CHECK(provided);
}

namespace {
reemotion::runtime::HostPackage syscall_package(const ir::Module &source,
                                                LlvmOptimization mode) {
  auto object = reemotion::test::compile_object(source, {mode});
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto linked = link_single_object(*object);
  REQUIRE_MESSAGE(linked, (linked ? "" : linked.error().message));
  const runtime::MemoryExports memory{&reemotion_mmio_read_v1,
                                      &reemotion_mmio_write_v1, test_clock_v2};
  auto missing = runtime::load_host_package(*linked, memory);
  REQUIRE_FALSE(missing);
  CHECK(missing.error().kind == runtime::LoadErrorKind::binding);
  auto loaded = runtime::load_host_package(*linked, memory,
                                           runtime::default_hle_exports());
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  CHECK(loaded->entry_signature() == 17);
  REQUIRE(loaded->entry());
  return std::move(*loaded);
}
ReEmotionEeContextV1 syscall_context() {
  ReEmotionEeContextV1 context{};
  context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  context.state_features = 1;
  context.pc = 0x1000;
  context.context_id = 123;
  context.gpr[3] = (ReEmotionB128(0xabcdef) << 64) | 0x12345678ffffffbdULL;
  context.gpr[4] = (ReEmotionB128(0xabcdef) << 64) | 0xdeadbeefffffffffULL;
  context.gpr[2] = (ReEmotionB128(0x87654321) << 64) | 1;
  return context;
}
} // namespace

TEST_CASE("Native SYSCALL ABI transports guest bits and reloads provider "
          "results with O3") {
  const auto source = fixture({(0x54321U << 6) | 0xcU, 0x00403025});
  {
    const auto mode = LlvmOptimization::o3;
    auto package = syscall_package(source, mode);
    auto context = syscall_context();
    TestMemoryView view{};
    ReEmotionHleMachine machine{};
    CHECK(invoke_entry(package.entry(), &view, &context, &machine) == 1);
    CHECK(machine.calls == 1);
    CHECK(machine.observed == &context);
    CHECK(machine.selector == 0xffffffbd);
    CHECK(machine.code20 == 0x54321);
    CHECK(machine.argument == 0xdeadbeefffffffffULL);
    CHECK(machine.pc == 0x1000);
    CHECK(machine.control == 0);
    CHECK(context.pc == 0x1008);
    CHECK(context.service_sequence == 1);
    CHECK(static_cast<uint64_t>(context.gpr[2]) == ~uint64_t(0));
    CHECK(static_cast<uint64_t>(context.gpr[2] >> 64) == 0x87654321);
    CHECK(static_cast<uint64_t>(context.gpr[6]) == ~uint64_t(0));
    CHECK(context.gpr[0] == 0);
  }
}

TEST_CASE("Syscall exits distinguish unperformed completed pending malformed "
          "and terminal replies") {
  auto package =
      syscall_package(fixture({0xc, 0x00403025}), LlvmOptimization::o3);
  for (unsigned scenario = 0; scenario < 14; ++scenario) {
    auto context = syscall_context();
    TestMemoryView view{};
    ReEmotionHleMachine machine{};
    uint32_t expected = 1, expected_pc = 0x1004;
    switch (scenario) {
    case 0:
      machine.action = 3;
      machine.progress = 0;
      machine.flags = 0;
      expected = 3;
      expected_pc = 0x1000;
      break;
    case 1:
      machine.action = 1;
      break;
    case 2:
      machine.progress = 2;
      machine.action = 1;
      machine.flags = 0;
      machine.token = 99;
      expected_pc = 0x1000;
      break;
    case 3:
      machine.defect = 1;
      expected = 4;
      expected_pc = 0x1000;
      break;
    case 4:
      machine.defect = 2;
      expected_pc = 0x7770;
      break;
    case 5:
      machine.action = 5;
      expected = 5;
      break;
    case 6:
      machine.progress = 0;
      machine.flags = 0;
      expected = 4;
      expected_pc = 0x1000;
      break;
    case 7:
      machine.flags |= 8;
      break;
    case 8:
      machine.defect = 3;
      expected = 4;
      expected_pc = 0x1000;
      break;
    case 9:
      machine.action = 99;
      expected = 4;
      expected_pc = 0x1000;
      break;
    case 10:
      machine.progress = 99;
      expected = 4;
      expected_pc = 0x1000;
      break;
    case 11:
      machine.flags |= 2;
      expected = 4;
      expected_pc = 0x1000;
      break;
    case 12:
      machine.callback_calls = 3;
      machine.action = 1;
      break;
    case 13:
      machine.callback_calls = 3;
      machine.progress = 0;
      machine.flags = 0;
      machine.action = 3;
      expected = 4;
      expected_pc = 0x1000;
      break;
    }
    CHECK(invoke_entry(package.entry(), &view, &context, &machine) == expected);
    CHECK(machine.calls == 1);
    CHECK(context.pc == expected_pc);
    CHECK(context.gpr[6] == 0); // No post-syscall instruction executed.
    if (scenario >= 12)
      CHECK(context.service_sequence == 4);
    if (scenario == 2) {
      CHECK(context.pending_operation == 99);
      CHECK(invoke_entry(package.entry(), &view, &context, &machine) == 3);
      CHECK(machine.calls == 1); // No replay of accepted work.
    }
  }
}

TEST_CASE(
    "SYSCALL in a branch delay slot captures control before Runtime edits") {
  // BEQ r2,r0,0x100c; syscall; OR r7,r2,r0; OR r6,r2,r0.
  auto package = syscall_package(
      fixture({0x10400002, 0xc, 0x00403825, 0x00403025}), LlvmOptimization::o3);
  auto context = syscall_context();
  context.gpr[2] &= ReEmotionB128(~uint64_t(0)) << 64;
  TestMemoryView view{};
  ReEmotionHleMachine machine{};
  CHECK(invoke_entry(package.entry(), &view, &context, &machine) == 1);
  CHECK(machine.pc == 0x1004);
  CHECK(machine.control == 3);
  CHECK(machine.target == 0x100c);
  CHECK(context.gpr[7] == 0);
  CHECK(static_cast<uint64_t>(context.gpr[6]) == ~uint64_t(0));
  context = syscall_context();
  context.gpr[2] = 0;
  machine = {};
  machine.action = 1;
  CHECK(invoke_entry(package.entry(), &view, &context, &machine) == 1);
  CHECK(context.pc == 0x100c);
  CHECK(context.control_flags == 0);
  CHECK(context.gpr[6] == 0);
}

TEST_CASE(
    "Completed syscall in a JR delay slot retains the full captured target") {
  // JR r2 captures the target before the mock overwrites r2 with its result.
  auto package =
      syscall_package(fixture({0x00400008, 0xc}), LlvmOptimization::o3);
  auto context = syscall_context();
  constexpr uint64_t target = 0x1234567880001000ULL;
  context.gpr[2] = target;
  TestMemoryView view{};
  ReEmotionHleMachine machine{};
  machine.action = REEMOTION_HLE_DISPATCH;
  CHECK(invoke_entry(package.entry(), &view, &context, &machine) ==
        REEMOTION_HLE_DISPATCH);
  CHECK(machine.pc == 0x1004);
  CHECK(machine.target == target);
  CHECK(machine.calls == 1);
  CHECK(context.pc == 0x80001000);
  CHECK(context.control_flags == 6);
  CHECK(context.captured_target == target);
  CHECK(static_cast<uint64_t>(context.gpr[2]) == machine.return_bits);
}

TEST_CASE("AOT and stub Modules optimize independently and link as LLVM IR") {
  auto source = fixture({0x8c820004, 0xa0820050, 0xc});
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    const auto mode = LlvmOptimization::o3;
    CAPTURE(target);
    CAPTURE(mode);
    LoweringOptions options{mode, {}, target, LlvmModuleOutput::aot};
    auto aot_text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(aot_text, (aot_text ? "" : aot_text.error().message));
    options.module_output = LlvmModuleOutput::stub;
    auto stub_text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(stub_text, (stub_text ? "" : stub_text.error().message));
    llvm::LLVMContext c;
    auto aot = parse(*aot_text, c);
    auto stub = parse(*stub_text, c);
    CHECK(aot->getTargetTriple() == stub->getTargetTriple());
    CHECK(aot->getDataLayout() == stub->getDataLayout());
    REQUIRE(aot->getGlobalVariable("reemotion_image_m1"));
    CHECK(stub->getGlobalVariable("reemotion_image_m1") == nullptr);
    CHECK(aot->getNamedMetadata("reemotion.regions") != nullptr);
    CHECK(stub->getNamedMetadata("reemotion.regions") == nullptr);
    for (auto &function : *aot)
      if (!function.isDeclaration())
        CHECK(function.getName() == "reemotion_lowered_m1");
    CHECK(stub->getFunction("reemotion_lowered_m1") == nullptr);
    for (auto &function : *aot)
      if (function.isDeclaration() && !function.isIntrinsic()) {
        auto *definition = stub->getFunction(function.getName());
        REQUIRE(definition);
        CHECK_FALSE(definition->isDeclaration());
        CHECK(definition->getFunctionType() == function.getFunctionType());
        CHECK(definition->getCallingConv() == function.getCallingConv());
        // The independent AOT optimizer must see opaque helper effects.
        CHECK_FALSE(function.onlyReadsMemory());
        CHECK_FALSE(function.doesNotAccessMemory());
      }
    CHECK_FALSE(llvm::Linker::linkModules(*aot, std::move(stub)));
    CHECK_FALSE(llvm::verifyModule(*aot));
    for (auto &function : *aot)
      if (!function.isIntrinsic() && function.isDeclaration())
        CHECK_FALSE(function.getName().starts_with("reemotion_stub_"));
    options.module_output = LlvmModuleOutput::aot;
    CHECK_FALSE(reemotion::test::compile_object(source, options));
    options.module_output = LlvmModuleOutput::stub;
    CHECK_FALSE(reemotion::test::compile_object(source, options));
  }
}

TEST_CASE("Memory access ABI remains valid with O3") {
  {
    const auto opt = LlvmOptimization::o3;
    llvm::LLVMContext c;
    auto m =
        parse(lower(fixture({0x8c820004, 0xa0820050, 0x80830000}), opt), c);
    for (const auto *name :
         {"reemotion_mmio_read_v1", "reemotion_mmio_write_v1"}) {
      auto *provider = m->getFunction(name);
      REQUIRE(provider);
      CHECK(provider->isDeclaration());
      CHECK_FALSE(provider->onlyReadsMemory());
      CHECK_FALSE(provider->doesNotAccessMemory());
      CHECK_FALSE(provider->hasFnAttribute(llvm::Attribute::Speculatable));
    }
  }
}

TEST_CASE("Ordinary RAM aliases and scratchpad execute without MMIO") {
  struct Provider {
    static uint32_t read(ReEmotionMemoryViewV1 *, uint64_t, uint32_t,
                         ReEmotionB128 *) {
      FAIL("Ordinary memory must not invoke MMIO");
      return 4;
    }
    static uint32_t write(ReEmotionMemoryViewV1 *, uint64_t, uint32_t, uint64_t,
                          uint64_t) {
      FAIL("Ordinary memory must not invoke MMIO");
      return 4;
    }
  };
  std::vector<uint8_t> ram(32 * 1024 * 1024), scratch(16 * 1024);
  ram[0x100000] = scratch[0] = 0x85;
  const auto mode = LlvmOptimization::o3;
  for (auto lui : {0x3c040010U, 0x3c047000U, 0x3c04a010U}) {
    auto object =
        reemotion::test::compile_object(fixture({lui, 0x8c820000}), {mode});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked, {Provider::read, Provider::write, test_clock_v2});
    REQUIRE(package);
    TestMemoryView view{};
    view.ram = ram.data();
    view.scratchpad = scratch.data();
    auto state = syscall_context();
    CHECK(invoke_entry(package->entry(), &view, &state) == 1);
    CHECK(static_cast<uint64_t>(state.gpr[2]) == 0x85);
    CHECK(state.pc == 0x1008);
  }
}

TEST_CASE("Lowering clones once at entry and publishes every executable exit") {
  llvm::LLVMContext c;
  auto m = parse(lower(fixture({0x24020007, 0x8c830004})), c);
  auto *f = m->getFunction("reemotion_lowered_m1");
  unsigned clones = 0, locals = 0;
  for (auto &bb : *f)
    for (auto &i : bb) {
      if (auto *slot = llvm::dyn_cast<llvm::AllocaInst>(&i))
        if (slot->getName() == "context") {
          ++locals;
          CHECK(slot->getAlign() == llvm::Align(64));
          CHECK(slot->getParent() == &f->getEntryBlock());
        }
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
        if (call->getCalledFunction()->getName() == "reemotion_stub_entry_v1") {
          ++clones;
          CHECK(call->getParent() == &f->getEntryBlock());
          CHECK(call->getArgOperand(0) == f->getArg(0));
          CHECK(call->getArgOperand(1) == f->getArg(1));
          CHECK(call->getArgOperand(2)->getName() == "context");
        }
    }
  CHECK(clones == 1);
  CHECK(locals == 1);
  for (auto &bb : *f)
    if (llvm::isa<llvm::ReturnInst>(bb.getTerminator()) &&
        bb.getName() != "entry_rejected") {
      // Failure status normalization can occur between publication and return.
      if (bb.getName() == "mapping_rejected")
        continue; // Entry mapping validation has not executed guest work.
      bool published = false;
      for (auto &i : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (call->getCalledFunction()->getName() == "sync_context") {
            published = true;
            CHECK(call->getArgOperand(0) == f->getArg(1));
            CHECK(call->getArgOperand(1)->getName() == "context");
          }
      if (bb.getName().starts_with("quota_failed") ||
          bb.getName().starts_with("source_changed")) {
        // The quota Pass uses the C helper's terminal publication contract.
        auto *helper = m->getFunction(bb.getName().starts_with("source_changed")
                                          ? "reemotion_stub_code_mismatch_v1"
                                          : "reemotion_stub_quota_point_v1");
        REQUIRE(helper);
        for (auto &body : *helper)
          for (auto &instruction : body)
            if (auto *sync = llvm::dyn_cast<llvm::CallInst>(&instruction))
              if (sync->getCalledFunction() &&
                  sync->getCalledFunction()->getName() == "sync_context")
                published = true;
      }
      CHECK(published);
    }
  auto *access = call(block(*m, "pc_00001000"));
  REQUIRE(access);
  CHECK(access->arg_size() == 6);
  for (auto &operand : access->args()) {
    auto *argument = operand.get();
    CHECK(argument != f->getArg(1));
    CHECK(argument->getName() != "context");
  }
}

TEST_CASE(
    "MMIO provider calls never receive context or synchronize CPU state") {
  llvm::LLVMContext c;
  auto m = parse(
      lower(fixture({0x3c041000, 0x3484f130, 0x8c820000, 0xa0820050})), c);
  for (const auto *name : {"reemotion_stub_guest_read_static_v1",
                           "reemotion_stub_guest_write_static_v1"}) {
    auto *helper = m->getFunction(name);
    REQUIRE(helper);
    for (auto &bb : *helper)
      for (auto &i : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
          auto *callee = call->getCalledFunction();
          REQUIRE(callee);
          CHECK(callee->getName() != "sync_context");
          CHECK(callee->getName() != "clone_context");
          if (!callee->isIntrinsic() && callee->isDeclaration())
            CHECK(callee->getName().starts_with("reemotion_mmio_"));
        }
  }
  // Ordinary inline helpers may remain calls. Check the context-free ABI in
  // optimized IR and actual addresses at execution, not constant propagation.
  llvm::LLVMContext optimized_context;
  auto optimized =
      parse(lower(fixture({0x3c041000, 0x3484f130, 0x8c820000, 0xa0820050}),
                  LlvmOptimization::o2),
            optimized_context);
  unsigned reads = 0, writes = 0;
  for (auto &function : *optimized)
    for (auto &bb : function)
      for (auto &i : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (auto *callee = call->getCalledFunction()) {
            if (callee->getName() == "reemotion_mmio_read_v1") {
              ++reads;
              CHECK(call->arg_size() == 4);
              CHECK(call->getArgOperand(1)->getType()->isIntegerTy(64));
            }
            if (callee->getName() == "reemotion_mmio_write_v1") {
              ++writes;
              CHECK(call->arg_size() == 5);
              CHECK(call->getArgOperand(1)->getType()->isIntegerTy(64));
            }
          }
  CHECK(reads > 0);
  CHECK(writes > 0);
  struct Provider {
    static uint32_t read(ReEmotionMemoryViewV1 *, uint64_t address,
                         uint32_t width, ReEmotionB128 *out) {
      CHECK(address == 0x1000f130);
      CHECK(width == 4);
      *out = 65;
      return 0;
    }
    static uint32_t write(ReEmotionMemoryViewV1 *, uint64_t address,
                          uint32_t width, uint64_t low, uint64_t high) {
      CHECK(address == 0x1000f180);
      CHECK(width == 1);
      CHECK(low == 65);
      CHECK(high == 0);
      return 0;
    }
  };
  auto object = reemotion::test::compile_object(
      fixture({0x3c041000, 0x3484f130, 0x8c820000, 0xa0820050}),
      {LlvmOptimization::o2});
  REQUIRE(object);
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto package = runtime::load_host_package(
      *linked, {Provider::read, Provider::write, test_clock_v2});
  REQUIRE(package);
  auto state = syscall_context();
  TestMemoryView view{};
  CHECK(invoke_entry(package->entry(), &view, &state) == 1);
  CHECK(state.pc == 0x1010);
  CHECK(static_cast<uint64_t>(state.gpr[2]) == 65);
  CHECK(static_cast<uint64_t>(state.gpr[4]) == 0x1000f130);
}

TEST_CASE(
    "LLVM emits standalone objects with guest initialization and package-owned "
    "memory helpers") {
  auto source = fixture({0});
  {
    const auto mode = LlvmOptimization::o3;
    auto result = reemotion::test::compile_object(source, {mode});
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    REQUIRE(result->size() >= 64);
    CHECK(std::to_integer<unsigned>((*result)[4]) == 2);
    CHECK(std::to_integer<unsigned>((*result)[16]) == 1);
    auto package = link_single_object(*result);
    REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  }
  auto bad = source;
  bad.instructions[0].guest_pc += 1;
  auto invalid = reemotion::test::compile_object(bad);
  REQUIRE_FALSE(invalid);
  CHECK(invalid.error().kind == CodegenErrorKind::lowering);
}

extern "C" {
void *reemotion_test_memcpy(void *, const void *, std::size_t);
void *reemotion_test_memmove(void *, const void *, std::size_t);
void *reemotion_test_memset(void *, int, std::size_t);
}
TEST_CASE("Freestanding package memory support preserves bounds and overlap") {
  std::array<unsigned char, 40> source{}, destination{};
  for (unsigned i = 0; i < source.size(); ++i)
    source[i] = i + 1;
  for (std::size_t count : {0U, 1U, 15U, 16U, 31U, 32U}) {
    destination.fill(0xee);
    CHECK(reemotion_test_memcpy(destination.data() + 3, source.data() + 2,
                                count) == destination.data() + 3);
    for (unsigned i = 0; i < destination.size(); ++i)
      CHECK(destination[i] == (i >= 3 && i < 3 + count ? source[i - 1] : 0xee));
    CHECK(reemotion_test_memset(destination.data() + 3, 0x1a5, count) ==
          destination.data() + 3);
    for (unsigned i = 3; i < 3 + count; ++i)
      CHECK(destination[i] == 0xa5);
  }
  for (bool backward : {false, true}) {
    auto actual = source, expected = source;
    auto from = backward ? 2U : 5U, to = backward ? 5U : 2U;
    for (unsigned i = 0; i < 25; ++i)
      expected[to + i] = source[from + i];
    CHECK(reemotion_test_memmove(actual.data() + to, actual.data() + from,
                                 25) == actual.data() + to);
    CHECK(actual == expected);
  }
  CHECK(reemotion_test_memcpy(nullptr, nullptr, 0) == nullptr);
  CHECK(reemotion_test_memmove(nullptr, nullptr, 0) == nullptr);
  CHECK(reemotion_test_memset(nullptr, 1, 0) == nullptr);
}

TEST_CASE("Integer specialization removes scalar dispatch in serial and "
          "ThinLTO AOT") {
  // Signed/unsigned multiply, secondary bank, accumulated product, HI/LO moves,
  // division and leading-sign count retain their existing C semantic source.
  auto source = fixture(
      {0x00221818, 0x00221819, 0x70221818, 0x70221819, 0x70221800, 0x70221801,
       0x70221820, 0x70221821, 0x00001810, 0x00001812, 0x70001810, 0x70001812,
       0x00200011, 0x00200013, 0x70200011, 0x70200013, 0x0022001a, 0x0022001b,
       0x7022001a, 0x7022001b, 0x70201804});
  auto check = [&](const std::string &text, bool specialized) {
    llvm::LLVMContext c;
    auto module = parse(text, c);
    REQUIRE(module);
    CHECK_FALSE(llvm::verifyModule(*module));
    unsigned dispatches = 0;
    for (auto &f : *module)
      if (f.getName().starts_with("reemotion_lowered_m"))
        for (auto &i : llvm::instructions(f))
          if (auto *call = llvm::dyn_cast<llvm::CallBase>(&i))
            if (auto *callee = call->getCalledFunction())
              dispatches += callee->getName() == "reemotion_stub_integer_v1" ||
                            callee->getName() == "reemotion_integer_effect" ||
                            callee->getName() == "reemotion_mmi_effect";
    if (specialized)
      CHECK(dispatches == 0);
    else
      CHECK(dispatches == 21);
  };
  for (auto mode : {LlvmOptimization::none, LlvmOptimization::o3}) {
    LoweringOptions options{mode};
    options.module_output = LlvmModuleOutput::aot;
    auto text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    check(*text, mode != LlvmOptimization::none);
  }
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    LoweringOptions options{LlvmOptimization::o3};
    options.target = target;
    options.threads = 1;
    auto units = compile_module_to_thinlto_llvm(source, options);
    REQUIRE_MESSAGE(units, (units ? "" : units.error().message));
    for (const auto &unit : *units)
      check(
          std::string(reinterpret_cast<const char *>(unit.data()), unit.size()),
          true);
    if (target == HostTarget::aarch64) {
      auto object = reemotion::test::compile_object(source, options);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      REQUIRE(object->size() > 20);
      CHECK((*object)[18] == std::byte{183});
      CHECK((*object)[19] == std::byte{0});
    }
  }
}

TEST_CASE(
    "Integer specialization retains unavailable accumulator guards in slots") {
  for (bool slot : {false, true}) {
    const auto source =
        slot ? fixture({0x10000001, 0x00221818}) : fixture({0x00221818});
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    auto cpu = syscall_context();
    cpu.state_features = 1; // GPR bank present; accumulator bank unavailable.
    cpu.gpr[1] = 7;
    cpu.gpr[2] = 9;
    cpu.gpr[3] = (ReEmotionB128(0x12345678) << 64) | 0xabcdef;
    cpu.lo0 = 0x11112222;
    cpu.hi0 = 0x33334444;
    std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                source.image.bytes.size());
    TestMemoryView view{ram.data()};
    ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
    CHECK(package->entry()(&machine, &cpu) == 3);
    CHECK(cpu.gpr[3] == ((ReEmotionB128(0x12345678) << 64) | 0xabcdef));
    CHECK(cpu.lo0 == 0x11112222);
    CHECK(cpu.hi0 == 0x33334444);
    CHECK(cpu.pc == (slot ? 0x1004 : 0x1000));
    CHECK(cpu.control_flags == (slot ? 3 : 0));
    CHECK(machine.ee_cost_fp8 == (slot ? 11 : 0));
  }
}

TEST_CASE("Extended scalar EE native execution agrees with the interpreter") {
  // Literal encodings exercise each newly lowered family, including overlapping
  // destinations, word extensions and every byte offset of merge accesses.
  const std::array words{
      0x00221824U, 0x3823ffffU, 0x00221827U, 0x0022182dU, 0x0022182fU,
      0x0022182aU, 0x2823ffffU, 0x2c23ffffU, 0x0022180aU, 0x0022180bU,
      0x00021fc3U, 0x00411804U, 0x00411806U, 0x00411807U, 0x00021ffaU,
      0x00021fbbU, 0x00021fffU, 0x00411814U, 0x00411816U, 0x00411817U,
      0x90230000U, 0x84230000U, 0x94230000U, 0x9c230000U, 0x78230003U,
      0x7c230003U, 0xa4230000U, 0x88230000U, 0x88230001U, 0x88230002U,
      0x88230003U, 0x98230000U, 0x98230001U, 0x98230002U, 0x98230003U,
      0xa8230000U, 0xa8230001U, 0xa8230002U, 0xa8230003U, 0xb8230000U,
      0xb8230001U, 0xb8230002U, 0xb8230003U, 0x68230003U, 0x6c230005U,
      0xb0230003U, 0xb4230005U, 0x70221ca9U, 0x70221c28U, 0x00221818U,
      0x00221819U, 0x70221818U, 0x70221819U, 0x0022001aU, 0x0022001bU,
      0x7022001aU, 0x7022001bU, 0x00001810U, 0x00001812U, 0x70001810U,
      0x70001812U, 0x00200011U, 0x00200013U, 0x70200011U, 0x70200013U,
      0x70221800U, 0x70201804U, 0x70001830U, 0x2023ffffU, 0x002203f4U};
  for (auto word : words) {
    INFO(word);
    auto source = fixture({word});
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto linked = link_single_object(*object);
    REQUIRE_MESSAGE(linked, (linked ? "" : linked.error().message));
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    for (uint64_t second :
         {UINT64_C(0), UINT64_C(0xffffffffffffffff), UINT64_C(0x80000000)}) {
      std::vector<uint8_t> native_ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(native_ram.data() + source.entry_pc,
                  source.image.bytes.data(), source.image.bytes.size());
      for (unsigned i = 0; i < 16; ++i)
        native_ram[0x2040 + i] = 0x80 + i;
      auto ir_ram = native_ram;
      TestMemoryView nv{native_ram.data(), nullptr, nullptr, 0, 0,
                        nullptr,           nullptr};
      TestMemoryView iv{ir_ram.data(), nullptr, nullptr, 0, 0,
                        nullptr,       nullptr};
      ReEmotionEeContextV1 n{};
      n.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      n.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      n.state_features = 7;
      n.pc = source.entry_pc;
      n.gpr[1] = (ReEmotionB128(0x876543210000ffffULL) << 64) | 0x2040;
      n.gpr[2] = (ReEmotionB128(0x1122334455667788ULL) << 64) | second;
      n.gpr[3] = (ReEmotionB128(0x7766554433221100ULL) << 64) |
                 UINT64_C(0x89abcdef01234567);
      n.lo0 = 0xffffffff;
      n.hi0 = 0x12345678;
      n.lo1 = 0xaabbccdd;
      n.hi1 = 0xff000000;
      auto interpreted = n;
      ReEmotionMachineV1 nm{&nv,     nullptr, 0,       UINT64_MAX,
                            nullptr, 0,       nullptr, 0};
      ReEmotionMachineV1 im{&iv,     nullptr, 0,       UINT64_MAX,
                            nullptr, 0,       nullptr, 0};
      interpreter::Environment environment;
      environment.memory = &iv;
      environment.machine = &im;
      environment.mmio.clock = test_clock_v2;
      auto outcome = interpreter::execute(*program, interpreted, environment);
      REQUIRE(outcome);
      CHECK(package->entry()(&nm, &n) ==
            static_cast<uint32_t>(outcome->reason));
      CHECK(std::memcmp(&n, &interpreted, sizeof(n)) == 0);
      CHECK(nm.ee_cost_fp8 == im.ee_cost_fp8);
      CHECK(native_ram == ir_ram);
    }
  }
}

TEST_CASE("Local return predictions retain unknown targets and slot effects") {
  // Both callers are reached from the admitted entry. The direct call predicts
  // 1010; the indirect caller's102c continuation needs the ordinary fallback.
  // Materialize the function pointer in owned code so the ordinary indirect
  // dispatcher admits the callee, independently of the new return prediction.
  const auto source =
      fixture({0x10800007, 0, 0x0c000410, 0, 0x2402000b, 0x08000412, 0, 0,
               0x24081040, 0x0100f809, 0x24080777, 0x24020016, 0x08000412, 0, 0,
               0, 0x03e00008, 0x26100001});
  {
    llvm::LLVMContext context;
    auto module = parse(lower(source, LlvmOptimization::o3), context);
    auto *hints = module->getNamedMetadata("reemotion.return.targets");
    REQUIRE(hints);
    REQUIRE(hints->getNumOperands() == 1);
    auto *row = hints->getOperand(0);
    REQUIRE(row->getNumOperands() == 2);
    CHECK(llvm::mdconst::extract<llvm::ConstantInt>(row->getOperand(0))
              ->getZExtValue() == 0x1040);
    CHECK(llvm::mdconst::extract<llvm::ConstantInt>(row->getOperand(1))
              ->getZExtValue() == 0x1010);
  }
  {
    llvm::LLVMContext context;
    auto module = parse(lower(source), context);
    CHECK_FALSE(module->getNamedMetadata("reemotion.return.targets"));
  }
  auto object = reemotion::test::compile_object(source, {LlvmOptimization::o3});
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto package = runtime::load_host_package(
      *linked,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
  REQUIRE(package);
  auto program = interpreter::prepare(source);
  REQUIRE(program);
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
              source.image.bytes.size());
  TestMemoryView view{ram.data()};
  for (unsigned scenario = 0; scenario < 3; ++scenario) {
    INFO(scenario);
    auto native = syscall_context();
    native.pc = scenario == 2 ? 0x1040 : 0x1000;
    native.gpr[4] = scenario == 0 ? 1 : 0;
    native.gpr[8] = 0x1040;
    native.gpr[16] = (ReEmotionB128(0x12345678) << 64) | 3;
    // A matching low32 must not make this noncanonical B64 target valid.
    native.gpr[31] = UINT64_C(0x100001010);
    auto reference = native;
    ReEmotionMachineV1 nm{&view, nullptr, 0, UINT64_MAX};
    ReEmotionMachineV1 im{&view, nullptr, 0, UINT64_MAX};
    interpreter::Environment environment;
    environment.memory = &view;
    environment.machine = &im;
    environment.mmio.clock = test_clock_v2;
    const auto expected =
        interpreter::execute(*program, reference, environment);
    REQUIRE(expected);
    CHECK(package->entry()(&nm, &native) ==
          static_cast<std::uint32_t>(expected->reason));
    CHECK(std::memcmp(&native, &reference, sizeof(native)) == 0);
    CHECK(nm.ee_cost_fp8 == im.ee_cost_fp8);
    CHECK(native.gpr[16] == ((ReEmotionB128(0x12345678) << 64) | 4));
    if (scenario == 2) {
      CHECK(native.control_flags == 6);
      CHECK(native.captured_target == UINT64_C(0x100001010));
    } else {
      CHECK(native.pc == 0x1048);
      CHECK((std::uint64_t(native.gpr[2])) == (scenario == 0 ? 11 : 22));
    }
  }
  LoweringOptions arm{LlvmOptimization::o3};
  arm.target = HostTarget::aarch64;
  auto cross = reemotion::test::compile_object(source, arm);
  REQUIRE_MESSAGE(cross, (cross ? "" : cross.error().message));
  REQUIRE(cross->size() > 20);
  CHECK((*cross)[18] == std::byte{183});
}

TEST_CASE("Return fanout above the prediction bound retains native execution") {
  std::vector<std::uint32_t> words(258);
  for (unsigned i = 0; i < 65; ++i)
    words[i * 2] = 0x0c000500; // JAL1400, each with its own continuation.
  words[130] = 0x08000502;     // J1408, outside the source image.
  words[256] = 0x03e00008;
  words[257] = 0x26100001; // Count actual returns in the guest delay slot.
  ir::SourceImage image;
  for (auto word : words)
    for (unsigned byte = 0; byte < 4; ++byte)
      image.bytes.push_back(std::byte((word >> (8 * byte)) & 255));
  const auto size = std::uint32_t(image.bytes.size());
  image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
  const ir::CodeRange range{0x1000, size};
  auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(source);
  {
    llvm::LLVMContext context;
    auto module = parse(lower(*source, LlvmOptimization::o3), context);
    auto *hints = module->getNamedMetadata("reemotion.return.targets");
    REQUIRE(hints);
    CHECK(hints->getNumOperands() == 0);
  }
  auto object =
      reemotion::test::compile_object(*source, {LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto package = runtime::load_host_package(
      *linked,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
  REQUIRE(package);
  auto native = syscall_context();
  native.gpr[16] = 7;
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  std::memcpy(ram.data() + 0x1000, source->image.bytes.data(),
              source->image.bytes.size());
  TestMemoryView view{ram.data()};
  ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
  CHECK(package->entry()(&machine, &native) == 1);
  CHECK(native.pc == 0x1408);
  CHECK(native.gpr[16] == 72);
  CHECK(machine.ee_cost_fp8 == 2358);
}

TEST_CASE("Integer faults in delay slots preserve the captured branch and "
          "prefix cost") {
  for (auto word : {0x20230001U, 0x002203f4U}) {
    const auto mode = LlvmOptimization::o3;
    auto source = fixture({0x10000001U, word, 0});
    auto object = reemotion::test::compile_object(source, {mode});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto loaded = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(loaded);
    ReEmotionEeContextV1 state{};
    state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    state.state_features = 7;
    state.pc = 0x1000;
    state.gpr[1] = state.gpr[2] = 0x7fffffff;
    state.gpr[3] = 99;
    TestMemoryView view{};
    ReEmotionMachineV1 machine{&view,   nullptr, 0,       UINT64_MAX,
                               nullptr, 0,       nullptr, 0};
    CHECK(loaded->entry()(&machine, &state) == 2);
    CHECK(state.pc == 0x1004);
    CHECK(state.branch_pc == 0x1000);
    CHECK(state.control_flags == 3);
    CHECK(state.captured_target == 0x1008);
    CHECK(state.gpr[3] == 99);
    CHECK(machine.ee_cost_fp8 == 11);
  }
}

TEST_CASE("Scalar branch capture and likely annulment agree with O3") {
  for (auto word :
       {0x10220002U, 0x14220002U, 0x50220002U, 0x54220002U, 0x04200002U,
        0x04210002U, 0x04310002U, 0x18200002U, 0x1c200002U, 0x08000403U}) {
    const auto mode = LlvmOptimization::o3;
    INFO(word);
    auto source = fixture({word, 0x24010063U, 0x2403002aU});
    auto object = reemotion::test::compile_object(source, {mode});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto loaded = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(loaded);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                source.image.bytes.size());
    TestMemoryView view{ram.data(), nullptr, nullptr, 0, 0, nullptr, nullptr};
    for (uint64_t first : {UINT64_C(0), UINT64_C(1), UINT64_MAX}) {
      ReEmotionEeContextV1 n{};
      n.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      n.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      n.state_features = 7;
      n.pc = 0x1000;
      n.gpr[1] = (ReEmotionB128(0xaabbccdd) << 64) | first;
      n.gpr[2] = 1;
      n.gpr[31] = ReEmotionB128(0x1234) << 64;
      auto interpreted = n;
      ReEmotionMachineV1 nm{&view,   nullptr, 0,       UINT64_MAX,
                            nullptr, 0,       nullptr, 0};
      ReEmotionMachineV1 im{&view,   nullptr, 0,       UINT64_MAX,
                            nullptr, 0,       nullptr, 0};
      interpreter::Environment e;
      e.memory = &view;
      e.machine = &im;
      e.mmio.clock = test_clock_v2;
      auto out = interpreter::execute(*program, interpreted, e);
      REQUIRE(out);
      CHECK(loaded->entry()(&nm, &n) == static_cast<uint32_t>(out->reason));
      CHECK(std::memcmp(&n, &interpreted, sizeof(n)) == 0);
      CHECK(nm.ee_cost_fp8 == im.ee_cost_fp8);
    }
  }
}

TEST_CASE("Merge MMIO rejects partial masks without device effects") {
  struct Provider {
    static uint32_t read(ReEmotionMemoryViewV1 *view, uint64_t, uint32_t,
                         ReEmotionB128 *out) {
      ++*reinterpret_cast<unsigned *>(view->ram);
      *out = 0x89abcdef;
      return 0;
    }
    static uint32_t write(ReEmotionMemoryViewV1 *view, uint64_t, uint32_t,
                          uint64_t, uint64_t) {
      ++*reinterpret_cast<unsigned *>(view->ram);
      return 0;
    }
  };
  for (auto word : {0x88230001U, 0x98230001U, 0xa8230001U, 0xb8230001U}) {
    auto source = fixture({word});
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto loaded = runtime::load_host_package(
        *linked, {Provider::read, Provider::write, test_clock_v2});
    REQUIRE(loaded);
    unsigned calls = 0;
    TestMemoryView view{reinterpret_cast<uint8_t *>(&calls),
                        nullptr,
                        nullptr,
                        0,
                        0,
                        nullptr,
                        nullptr};
    ReEmotionEeContextV1 c{};
    c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    c.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    c.pc = 0x1000;
    c.state_features = 7;
    c.gpr[1] = 0x1000f130;
    c.gpr[3] = ReEmotionB128(0x12345678) << 64;
    const auto before = c;
    CHECK(invoke_entry(loaded->entry(), &view, &c) == 3);
    CHECK(calls == 0);
    CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
  }
}

TEST_CASE(
    "COP0 native IR and raw fetch share register state and committed costs") {
  for (const auto words :
       {std::initializer_list<uint32_t>{0x40026000, 0x42000039, 0x40036000,
                                        0x42000038, 0x40046000},
        std::initializer_list<uint32_t>{0x4081e000, 0x4002e000, 0x4000e000},
        std::initializer_list<uint32_t>{0x40813000, 0x40023000},
        std::initializer_list<uint32_t>{0x40816000, 0x44020000},
        std::initializer_list<uint32_t>{0x10000001, 0x40026000, 0},
        std::initializer_list<uint32_t>{0x2403000b, 0x40024800},
        std::initializer_list<uint32_t>{0x10000001, 0x40813000, 0}}) {
    const auto mode = LlvmOptimization::o3;
    auto source = fixture(words);
    auto object = reemotion::test::compile_object(source, {mode});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto loaded = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(loaded);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                source.image.bytes.size());
    TestMemoryView view{ram.data(), nullptr, nullptr, 0, 0, nullptr, nullptr};
    for (uint32_t input : {0U, 7U, 48U, 0x60000001U, 0xf0012345U}) {
      ReEmotionEeContextV1 n{};
      n.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      n.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      n.state_features =
          7 | REEMOTION_EE_COP1_ACCESS_BOUND | REEMOTION_EE_COP1_ACCESS_ENABLED;
      n.pc = 0x1000;
      n.gpr[1] = (ReEmotionB128(0x8877665544332211ULL) << 64) | input;
      n.gpr[2] = ReEmotionB128(0x1122334455667788ULL) << 64;
      n.fpr[0] = 0x89abcdef;
      auto i = n, raw = n;
      ReEmotionCop0StateV1 nb{2, 0x20010001, 0, 47, 0x89abcdef, {0, 0, 0}};
      auto ib = nb, rb = nb;
      ReEmotionMachineV1 nm{&view, nullptr, 0, UINT64_MAX, nullptr, 0, &nb, 0};
      ReEmotionMachineV1 im{&view, nullptr, 0, UINT64_MAX, nullptr, 0, &ib, 0};
      ReEmotionMachineV1 rm{&view, nullptr, 0, UINT64_MAX, nullptr, 0, &rb, 0};
      interpreter::Environment e;
      e.memory = &view;
      e.machine = &im;
      e.mmio.clock = test_clock_v2;
      e.cop1 = interpreter::Cop1Access::enabled;
      auto out = interpreter::execute(*program, i, e);
      REQUIRE(out);
      e.machine = &rm;
      interpreter::RunOptions run;
      run.return_pc = 0x1000 + words.size() * 4;
      auto fetched =
          interpreter::execute_memory(loaded->guest_image(), raw, e, run);
      REQUIRE(fetched);
      CHECK(loaded->entry()(&nm, &n) == static_cast<uint32_t>(out->reason));
      // The explicit snippet return gate matches canonical IR's finite range.
      // Product raw execution may continue into other current guest bytes.
      CHECK(std::memcmp(&n, &i, sizeof(n)) == 0);
      CHECK(std::memcmp(&n, &raw, sizeof(n)) == 0);
      CHECK(std::memcmp(&nb, &ib, sizeof(nb)) == 0);
      CHECK(std::memcmp(&nb, &rb, sizeof(nb)) == 0);
      CHECK(nm.ee_cost_fp8 == im.ee_cost_fp8);
      CHECK(nm.ee_cost_fp8 == rm.ee_cost_fp8);
      if (words.begin()[0] == 0x40026000) {
        CHECK(n.gpr[2] ==
              ((ReEmotionB128(0x1122334455667788ULL) << 64) | 0x20010001));
        CHECK(n.gpr[3] == 0x20000001);
        CHECK(n.gpr[4] == 0x20010001);
      }
    }
  }
}

TEST_CASE("Static mapping stage changes in slots preserve state cost and "
          "backing across engines") {
  // A branch commits TLBWI in its slot, then an ASID change hides the pair.
  // Raw and canonical execution terminate at the same precise BREAK request.
  const auto source =
      fixture({0x24080028, 0x40880000, 0x3c084000, 0x40885000, 0x3408601e,
               0x40881000, 0x3408605e, 0x40881800, 0x10000001, 0x42000002,
               0x3c094000, 0x8d220000, 0x24080001, 0x40885000, 0x0000000d});
  auto plan = ir::analyze_static_tlb(source);
  REQUIRE_MESSAGE(plan, (plan ? "" : plan.error().message));
  REQUIRE(plan->steps.size() == 2);
  CHECK(plan->steps[0].pc == 0x1024);
  auto program = interpreter::prepare(source);
  REQUIRE(program);
  {
    const auto mode = LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(source, {mode});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2},
        runtime::default_hle_exports());
    REQUIRE(package);
    std::array<ReEmotionEeContextV1, 3> contexts{};
    std::array<ReEmotionCop0StateV1, 3> banks{};
    std::array<uint64_t, 3> costs{};
    for (unsigned engine = 0; engine < 3; ++engine) {
      runtime::MappingBinding binding(plan.value());
      std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                  source.image.bytes.size());
      ram[0x180000] = 0x78;
      ram[0x180001] = 0x56;
      ram[0x180002] = 0x34;
      ram[0x180003] = 0x12;
      ReEmotionMemoryViewV1 view{};
      view.ram = ram.data();
      view.mapping = &binding.state;
      auto &c = contexts[engine];
      auto &bank = banks[engine];
      c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      c.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      c.pc = 0x1000;
      c.state_features = 7;
      bank.layout_id = REEMOTION_COP0_LAYOUT;
      bank.random = 47;
      ReEmotionMachineV1 machine{&view,   nullptr, 0,     UINT64_MAX,
                                 nullptr, 0,       &bank, 0};
      if (engine == 0)
        CHECK(package->entry()(&machine, &c) == 2);
      else {
        interpreter::Environment environment;
        environment.memory = &view;
        environment.machine = &machine;
        environment.mmio.clock = test_clock_v2;
        auto out = engine == 1 ? interpreter::execute(*program, c, environment)
                               : interpreter::execute_memory(
                                     package->guest_image(), c, environment);
        REQUIRE(out);
        CHECK(out->reason == interpreter::ExitReason::guest_fault);
      }
      CHECK(binding.state.stage == 2);
      CHECK(c.gpr[2] == 0x12345678);
      CHECK(c.pc == 0x1038);
      CHECK(c.control_flags == 0);
      costs[engine] = machine.ee_cost_fp8;
    }
    for (unsigned engine = 1; engine < 3; ++engine) {
      CHECK(std::memcmp(&contexts[0], &contexts[engine], sizeof(contexts[0])) ==
            0);
      CHECK(std::memcmp(&banks[0], &banks[engine], sizeof(banks[0])) == 0);
      CHECK(costs[0] == costs[engine]);
    }
  }
}

TEST_CASE(
    "CPU segment permissions agree across native canonical and raw execution") {
  // Independent RAM instances keep writes from influencing the other engines.
  for (auto words : {std::initializer_list<uint32_t>{0x8c230000, 0x0000000d},
                     {0xac230000, 0x0000000d},
                     {0x88230001, 0x0000000d},
                     {0xa8230001, 0x0000000d},
                     {0x78230003, 0x0000000d},
                     {0x7c230003, 0x0000000d}}) {
    const auto source = fixture(words);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    {
      const auto mode = LlvmOptimization::o3;
      auto object = reemotion::test::compile_object(source, {mode});
      REQUIRE(object);
      auto linked = link_single_object(*object);
      REQUIRE(linked);
      auto package = runtime::load_host_package(
          *linked,
          {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
      REQUIRE(package);
      for (uint32_t status :
           {0x10020c01U, 0x10020c11U, 0x10020c09U, 0x10020c13U, 0x10020c15U})
        for (uint64_t address :
             {UINT64_C(0x1800), UINT64_C(0x80001800),
              UINT64_C(0xffffffffa0001800), UINT64_C(0x100001800)}) {
          std::array<ReEmotionEeContextV1, 3> cpu{};
          std::array<uint64_t, 3> costs{};
          std::array<std::vector<uint8_t>, 3> memories;
          const bool canonical = address != UINT64_C(0x100001800);
          const bool allowed = canonical && (address == 0x1800 ||
                                             !(status & 0x18) || (status & 6));
          for (unsigned engine = 0; engine < 3; ++engine) {
            auto &ram = memories[engine];
            ram.resize(REEMOTION_STUB_RAM_BYTES);
            std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                        source.image.bytes.size());
            ram[0x1800] = 0x80;
            TestMemoryView view{ram.data()};
            auto &c = cpu[engine];
            c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
            c.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
            c.state_features = 7;
            c.pc = 0x1000;
            c.gpr[1] = address;
            c.gpr[3] =
                (ReEmotionB128(0x123456789abcdef0ULL) << 64) | 0x89abcdef;
            ReEmotionCop0StateV1 bank{};
            bank.layout_id = REEMOTION_COP0_LAYOUT;
            bank.status = status;
            bank.random = 47;
            ReEmotionMachineV1 machine{&view,   nullptr, 0,     UINT64_MAX,
                                       nullptr, 0,       &bank, 0};
            if (!engine)
              CHECK(package->entry()(&machine, &c) == 2);
            else {
              interpreter::Environment e;
              e.memory = &view;
              e.machine = &machine;
              e.mmio.clock = test_clock_v2;
              auto out = engine == 1 ? interpreter::execute(*program, c, e)
                                     : interpreter::execute_memory(
                                           package->guest_image(), c, e);
              REQUIRE(out);
              CHECK(out->reason == interpreter::ExitReason::guest_fault);
              CHECK(out->retired == (allowed ? 1 : 0));
            }
            CHECK(c.pc == (allowed ? 0x1004 : 0x1000));
            costs[engine] = machine.ee_cost_fp8;
          }
          for (unsigned engine = 1; engine < 3; ++engine) {
            CHECK(std::memcmp(&cpu[0], &cpu[engine], sizeof(cpu[0])) == 0);
            CHECK(costs[0] == costs[engine]);
            CHECK(memories[0] == memories[engine]);
          }
        }
    }
  }
}

TEST_CASE("Mode changes fault subsequent high native fetch after committing "
          "their slot") {
  for (auto words :
       {std::initializer_list<uint32_t>{0x40816000, 0x24420001, 0x0000000d},
        {0x10000001, 0x40816000, 0x24420001, 0x0000000d}}) {
    auto source = fixture(words, 0x80001000);
    source.image.regions[0].physical_address = 0x1000;
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    std::array<ReEmotionEeContextV1, 3> cpu{};
    std::array<uint64_t, 3> costs{};
    for (unsigned engine = 0; engine < 3; ++engine) {
      std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                  source.image.bytes.size());
      TestMemoryView view{ram.data()};
      ReEmotionCop0StateV1 bank{};
      bank.layout_id = REEMOTION_COP0_LAYOUT;
      bank.status = REEMOTION_COP0_HLE_INITIAL_STATUS;
      bank.random = 47;
      auto &c = cpu[engine];
      c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      c.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      c.state_features = 7;
      c.pc = source.entry_pc;
      c.gpr[1] = REEMOTION_COP0_HLE_INITIAL_STATUS | 0x10;
      ReEmotionMachineV1 machine{&view,   nullptr, 0,     UINT64_MAX,
                                 nullptr, 0,       &bank, 0};
      if (!engine)
        CHECK(package->entry()(&machine, &c) == 2);
      else {
        interpreter::Environment e;
        e.memory = &view;
        e.machine = &machine;
        e.mmio.clock = test_clock_v2;
        auto out =
            engine == 1
                ? interpreter::execute(*program, c, e)
                : interpreter::execute_memory(package->guest_image(), c, e);
        REQUIRE(out);
        CHECK(out->fault == interpreter::Fault::instruction_fetch);
        CHECK(out->retired == (words.size() == 3 ? 1 : 2));
      }
      CHECK(bank.status == (REEMOTION_COP0_HLE_INITIAL_STATUS | 0x10));
      CHECK(c.pc == source.entry_pc + (words.size() == 3 ? 4 : 8));
      CHECK(c.gpr[2] == 0);
      costs[engine] = machine.ee_cost_fp8;
    }
    for (unsigned engine = 1; engine < 3; ++engine) {
      CHECK(std::memcmp(&cpu[0], &cpu[engine], sizeof(cpu[0])) == 0);
      CHECK(costs[0] == costs[engine]);
    }
  }
}

TEST_CASE("Denied high MMIO in a delay slot never reaches the provider") {
  struct Provider {
    static uint32_t read(ReEmotionMemoryViewV1 *view, uint64_t, uint32_t,
                         ReEmotionB128 *out) {
      ++view->ram[0];
      *out = 7;
      return 0;
    }
    static uint32_t write(ReEmotionMemoryViewV1 *view, uint64_t, uint32_t,
                          uint64_t, uint64_t) {
      ++view->ram[0];
      return 0;
    }
  };
  for (auto words :
       {std::initializer_list<uint32_t>{0x10000001, 0x8c230000, 0x0000000d},
        {0x10000001, 0xac230000, 0x0000000d}}) {
    const auto source = fixture(words);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked, {Provider::read, Provider::write, test_clock_v2});
    REQUIRE(package);
    for (unsigned engine = 0; engine < 3; ++engine) {
      std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                  source.image.bytes.size());
      TestMemoryView view{ram.data()};
      ReEmotionCop0StateV1 bank{};
      bank.layout_id = REEMOTION_COP0_LAYOUT;
      bank.status = 0x10020c11;
      bank.random = 47;
      ReEmotionEeContextV1 c{};
      c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
      c.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
      c.state_features = 7;
      c.pc = source.entry_pc;
      c.gpr[1] = 0xffffffffb000f130ULL;
      c.gpr[3] = 99;
      ReEmotionMachineV1 machine{&view,   nullptr, 0,     UINT64_MAX,
                                 nullptr, 0,       &bank, 0};
      if (!engine)
        CHECK(package->entry()(&machine, &c) == 2);
      else {
        interpreter::Environment e;
        e.memory = &view;
        e.machine = &machine;
        e.mmio = {Provider::read, Provider::write, test_clock_v2};
        auto out =
            engine == 1
                ? interpreter::execute(*program, c, e)
                : interpreter::execute_memory(package->guest_image(), c, e);
        REQUIRE(out);
        CHECK(out->reason == interpreter::ExitReason::guest_fault);
        CHECK(out->retired == 1);
      }
      CHECK(ram[0] == 0);
      CHECK(c.gpr[3] == 99);
      CHECK(c.pc == 0x1004);
      CHECK(c.control_flags == 3);
      CHECK(c.branch_pc == 0x1000);
      CHECK(c.after_delay_pc == 0x1008);
      CHECK(machine.ee_cost_fp8 ==
            11); // Only the committed branch, not its failed slot.
    }
  }
}

TEST_CASE(
    "AOT profiling is opt-in across text, ThinLTO and executable packages") {
  const auto source = fixture({0x24020001});
  LoweringOptions options;
  options.optimization = LlvmOptimization::o3;
  const auto plain = lower_module_to_llvm(source, options);
  REQUIRE(plain);
  CHECK(plain->find("reemotion_profile_") == std::string::npos);
  options.profiling = true;
  for (const auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    options.target = target;
    const auto text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    CHECK(text->find("@reemotion_profile_begin_v1") != std::string::npos);
    CHECK(text->find("@reemotion_profile_end_v1") != std::string::npos);
    llvm::LLVMContext c;
    auto module = parse(*text, c);
    CHECK_FALSE(llvm::verifyModule(*module));
  }
  options.target = HostTarget::x86_64;
  auto object = reemotion::test::compile_object(source, options);
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto bytes = link_single_object(*object);
  REQUIRE_MESSAGE(bytes, (bytes ? "" : bytes.error().message));
  auto package = runtime::load_host_package(
      *bytes, {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  CHECK(package->has_profiling());
  profiling::TraceSession session(true);
  ReEmotionEeContextV1 state{};
  state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  state.state_features = 1;
  state.pc = 0x1000;
  TestMemoryView view{};
  ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
  CHECK(package->entry()(&machine, &state) == 1);
  CHECK(state.gpr[2] == 1);
  CHECK(machine.ee_cost_fp8 == 9);
  session.finish();
#if REEMOTION_ENABLE_PROFILING
  const auto stats = session.snapshot();
  CHECK(stats.unfinished == 0);
  CHECK(stats.invalid_tokens == 0);
  CHECK(stats.completed_spans >= 1);
  CHECK(stats.points == stats.completed_spans * 2);
#endif
}

TEST_CASE("Helper-only profiling reaches serial and ThinLTO outputs on both "
          "targets") {
  auto source = fixture({0x10000001, 0x00221818, 0x24020001});
  LoweringOptions options{LlvmOptimization::o3};
  options.profiling_helpers = true;
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling = true;
  options.profiling_accesses = true;
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling_accesses = false;
  options.profiling_points = {0x1000};
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling_points.clear();
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    options.target = target;
    auto text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    llvm::LLVMContext c;
    auto m = parse(*text, c);
    REQUIRE(m);
    CHECK_FALSE(llvm::verifyModule(*m));
    unsigned seen = 0;
    for (auto &f : *m)
      for (auto &i : llvm::instructions(f))
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
            call && call->getCalledFunction() &&
            call->getCalledFunction()->getName() ==
                "reemotion_profile_begin_v1") {
          CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(0))
                    ->getZExtValue() == 54);
          ++seen;
        }
    // Small optimized fixtures may inline away every selected helper. Only
    // surviving definitions are timed; the synthetic Pass fixture proves
    // insertion, and this integration check forbids unrelated region probes.
    (void)seen;
    auto object = reemotion::test::compile_object(source, options);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    CHECK(object->size() > 20);
    if (target == HostTarget::aarch64)
      CHECK((*object)[18] == std::byte{183});
  }
}

TEST_CASE("Selected guest profiling points survive merged call entries without "
          "changing EE state") {
  const auto source = fixture({0x0c000408, 0, 0x0c000408, 0, 0x0800040c, 0, 0,
                               0, 0x20420001, 0x03e00008, 0, 0});
  // Two calls to1020, returning to1008/1010, then dispatch to1030.
  std::array<ReEmotionEeContextV1, 2> states{};
  std::array<std::uint64_t, 2> costs{};
  struct Temporary {
    char path[64] = "/tmp/reemotion-guest-points-XXXXXX";
    ~Temporary() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } temporary;
  REQUIRE(::mkdtemp(temporary.path));
  for (unsigned instrumented = 0; instrumented < 2; ++instrumented) {
    LoweringOptions options{LlvmOptimization::o3};
    options.profiling = instrumented;
    if (instrumented)
      options.profiling_points = {0x1020, 0x1008, 0x1010};
    auto object = reemotion::test::compile_object(source, options);
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto bytes = link_single_object(*object);
    REQUIRE(bytes);
    auto package = runtime::load_host_package(
        *bytes,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    auto &state = states[instrumented];
    state = syscall_context();
    state.gpr[2] = 0;
    TestMemoryView view{};
    ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
    auto output = profiling::BinarySession::create(
        {.path = std::filesystem::path(temporary.path) /
                 (std::to_string(instrumented) + ".reprof")});
    REQUIRE(output);
    profiling::TraceSession session(true);
    CHECK(package->entry()(&machine, &state) == 1);
    session.finish();
    CHECK(state.pc == 0x1030);
    CHECK(state.gpr[2] == 2);
    CHECK(machine.ee_cost_fp8 == 108);
    costs[instrumented] = machine.ee_cost_fp8;
#if REEMOTION_ENABLE_PROFILING
    CHECK(session.snapshot().completed_spans == 0);
    CHECK(session.snapshot().points == (instrumented ? 4 : 0));
    CHECK(session.snapshot().invalid_tokens == 0);
    CHECK(session.snapshot().unfinished == 0);
#endif
    REQUIRE((*output)->finish());
  }
  CHECK(std::memcmp(&states[0], &states[1], sizeof(states[0])) == 0);
  CHECK(costs[0] == costs[1]);
  LoweringOptions options{LlvmOptimization::o3};
  options.profiling_points = {0x1020};
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling = true;
  options.profiling_points = {0x1021};
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling_points = {0x1004}; // A delay slot is not a block arrival.
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling_points = {0x1020};
  options.profiling_accesses = true;
  CHECK_FALSE(lower_module_to_llvm(source, options));
  options.profiling_accesses = false;
  options.target = HostTarget::aarch64;
  const auto arm = reemotion::test::compile_object(source, options);
  REQUIRE_MESSAGE(arm, (arm ? "" : arm.error().message));
  REQUIRE(arm->size() > 20);
  CHECK((*arm)[18] == std::byte{183});
}

TEST_CASE("Native ADDI keeps signed overflow, upper GPR bits and delay-slot "
          "prefixes") {
  struct Row {
    std::uint32_t word, input;
    std::uint64_t expected;
    unsigned branch, reason, cost;
    bool changed;
  };
  const Row rows[] = {
      {0x20a4ffff, 0, UINT64_MAX, 0, 1, 9, true},
      {0x20a4ffff, 0x80000000, 0, 0, 2, 0, false},
      {0x20a4ffff, 0x7fffffff, 0x7ffffffe, 0, 1, 9, true},
      {0x20a40001, 0x7fffffff, 0, 0, 2, 0, false},
      {0x20a40001, 0x80000000, UINT64_C(0xffffffff80000001), 0, 1, 9, true},
      {0x20a40001, 0xffffffff, 0, 0, 1, 9, true},
      {0x2084ffff, 0, UINT64_MAX, 0, 1, 9, true},
      {0x2084ffff, 0x80000000, 0, 0, 2, 0, false},
      {0x20a00001, 0x7fffffff, 0, 0, 2, 0, false},
      {0x20a00001, 0, 0, 0, 1, 9, false},
      // Weighted policy2 charges BEQ/BEQL11, ADDI9; annulled slots cost0.
      {0x20a40001, 0x7fffffff, 0, 1, 2, 11, false},
      {0x20a40001, 0, 1, 1, 1, 20, true},
      {0x20a40001, 0x7fffffff, 0, 2, 1, 11, false}};
  for (const auto &row : rows) {
    CAPTURE(row.word);
    CAPTURE(row.input);
    CAPTURE(row.branch);
    const auto source =
        row.branch
            ? fixture({row.branch == 2 ? 0x50010001u : 0x10000001u, row.word})
            : fixture({row.word});
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    std::array<ReEmotionEeContextV1, 2> cpus{};
    for (unsigned engine = 0; engine < 2; ++engine) {
      std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                  source.image.bytes.size());
      TestMemoryView view{ram.data()};
      auto &cpu = cpus[engine];
      cpu = syscall_context();
      cpu.gpr[1] = 1;
      cpu.gpr[4] = (ReEmotionB128(0xaabbccdd) << 64) | 0x12345678;
      cpu.gpr[(row.word >> 21) & 31] =
          (ReEmotionB128(0x0123456789abcdefULL) << 64) |
          UINT64_C(0xfeedbeef00000000) | row.input;
      const auto destination = (row.word >> 16) & 31;
      const auto before = cpu.gpr[destination];
      ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
      if (!engine)
        CHECK(package->entry()(&machine, &cpu) == row.reason);
      else {
        interpreter::Environment environment;
        environment.memory = &view;
        environment.machine = &machine;
        environment.mmio = {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
                            test_clock_v2};
        auto result = interpreter::execute(*program, cpu, environment);
        REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
        CHECK(result->reason == (row.reason == 2
                                     ? interpreter::ExitReason::guest_fault
                                     : interpreter::ExitReason::dispatch));
      }
      CHECK(machine.ee_cost_fp8 == row.cost);
      CHECK(cpu.gpr[destination] ==
            (row.changed ? ((before & (~ReEmotionB128(0) << 64)) | row.expected)
                         : before));
      CHECK(cpu.pc == (row.reason == 2 ? (row.branch ? 0x1004 : 0x1000)
                                       : (row.branch ? 0x1008 : 0x1004)));
    }
    CHECK(std::memcmp(&cpus[0], &cpus[1], sizeof(cpus[0])) == 0);
  }
}

TEST_CASE(
    "Partitioned EE loop retains B128 GPR state across private tail calls") {
  ir::SourceImage image;
  std::vector<uint32_t> words{0x24030014}; // 20 iterations
  words.insert(words.end(), 513, 0);
  words.insert(words.end(), {0x24420001, 0x2463ffff, 0x1460fffd, 0});
  words.insert(words.end(), 33, 0);
  for (auto word : words)
    for (unsigned n = 0; n < 4; ++n)
      image.bytes.push_back(std::byte(word >> (8 * n)));
  auto size = uint32_t(image.bytes.size());
  image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
  ir::CodeRange range{0x1000, size};
  auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(source);
  LoweringOptions unoptimized;
  unoptimized.optimization = LlvmOptimization::none;
  unoptimized.threads = 1;
  auto units = compile_module_to_thinlto_llvm(*source, unoptimized);
  REQUIRE(units);
  for (const auto &text : *units) {
    llvm::LLVMContext c;
    auto module = parse(text, c);
    for (auto &f : *module)
      if (!f.isDeclaration() && f.getName().contains("_region_") &&
          f.arg_size() == 6) {
        CHECK(f.getArg(4)->use_empty());
        CHECK(f.getArg(5)->use_empty());
      }
  }
  LoweringOptions options;
  options.optimization = LlvmOptimization::o3;
  options.profiling = true;
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
  auto cross = options;
  cross.target = HostTarget::aarch64;
  auto arm = reemotion::test::compile_object(*source, cross);
  REQUIRE_MESSAGE(arm, (arm ? "" : arm.error().message));
  REQUIRE(arm->size() > 20);
  CHECK((*arm)[18] == std::byte{183});
  CHECK((*arm)[19] == std::byte{0});
#endif
  auto object = reemotion::test::compile_object(*source, options);
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto bytes = link_single_object(*object);
  REQUIRE(bytes);
  auto package = runtime::load_host_package(
      *bytes, {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  ReEmotionEeContextV1 state{};
  state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  state.state_features = 1;
  state.pc = 0x1000;
  state.gpr[2] = (ReEmotionB128(0xabcddcba01234567ULL) << 64) | 0x7ffffffe;
  TestMemoryView view{};
  ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
  CHECK(package->entry()(&machine, &state) == 1);
  CHECK(uint64_t(state.gpr[2]) == 0xffffffff80000012ULL);
  CHECK(uint64_t(state.gpr[2] >> 64) == 0xabcddcba01234567ULL);
  CHECK(state.gpr[3] == 0);
  CHECK(state.pc == 0x1000 + size);
}

TEST_CASE("Partitioned SSA loops preserve mixed lanes, observers and failure "
          "prefixes") {
  struct Clock {
    unsigned calls{}, fail_after{};
    static uint32_t update(ReEmotionMachineV1 *machine) {
      auto &self = *static_cast<Clock *>(machine->clock_service);
      ++self.calls;
      if (self.fail_after && self.calls == self.fail_after)
        return 4;
      machine->ee_next_boundary_fp8 = machine->ee_cost_fp8 + 1000;
      return 0;
    }
  };
  for (bool packed : {false, true})
    for (bool observer : {false, true}) {
      INFO(packed, observer);
      std::vector<uint32_t> words{0x64080014};    // daddiu t0, zero, 20
      words.insert(words.end(), 530, 0x654a0001); // cold t2 increments
      auto loop = words.size();
      if (packed)
        words.insert(words.end(), {0x72118008, 0x72539008, 0x721284c9,
                                   0x7295a048, 0x725494a9});
      else
        words.insert(words.end(), {0x0211802d, 0x0253902d, 0x02128026,
                                   0x0295a02f, 0x02549025});
      // A word write preserves high64 and must sign-extend low32 correctly.
      words.push_back(0x24420001);
      if (observer) {
        words.push_back(0x0000000c); // ordinary CPU-observing SYSCALL
        words.push_back(0x0202802d); // consume the callback's v0 result
      }
      words.push_back(0x6508ffff);
      auto branch = words.size();
      words.push_back(0x15000000 | uint16_t(int(loop) - int(branch) - 1));
      words.push_back(0x25290001); // executed branch slot, addiu t1,t1,1
      // Failure after the completed loop must preserve all accumulated lanes.
      words.push_back(0x8c060001);
      ir::SourceImage image;
      for (auto word : words)
        for (unsigned byte = 0; byte < 4; ++byte)
          image.bytes.push_back(std::byte(word >> (8 * byte)));
      const auto size = uint32_t(image.bytes.size());
      image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
      ir::CodeRange range{0x1000, size};
      auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
      REQUIRE(source);
      auto object = reemotion::test::compile_object(*source);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      auto linked = link_single_object(*object);
      REQUIRE(linked);
      auto package = runtime::load_host_package(
          *linked,
          {reemotion_mmio_read_v1, reemotion_mmio_write_v1, Clock::update},
          runtime::default_hle_exports());
      REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
      auto program = interpreter::prepare(*source);
      REQUIRE(program);
      std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x1000, source->image.bytes.data(), size);
      TestMemoryView view{ram.data()};
      for (unsigned fail_after : {0u, 1u, 2u}) {
        ReEmotionEeContextV1 initial{};
        initial.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
        initial.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
        initial.state_features = 7;
        initial.context_id = 123;
        initial.pc = 0x1000;
        for (unsigned r = 1; r < 32; ++r)
          initial.gpr[r] = (ReEmotionB128(0xdeadbeef00000000ULL + r) << 64) |
                           uint64_t(0x7fffffffu + r);
        initial.gpr[2] =
            (initial.gpr[2] & (~ReEmotionB128(0) << 64)) | 0x7ffffffe;
        auto native = initial, reference = initial;
        Clock nc{0, fail_after}, ic{0, fail_after};
        ReEmotionHleMachine nh{}, ih{};
        nh.return_bits = ih.return_bits = 0x80000001;
        ReEmotionMachineV1 nm{&view, &nh, 0, 1, &nc};
        ReEmotionMachineV1 im{&view, &ih, 0, 1, &ic};
        interpreter::Environment e;
        e.memory = &view;
        e.machine = &im;
        e.mmio.clock = Clock::update;
        e.hle_machine = &ih;
        e.syscall = reemotion_ee_syscall_v2;
        auto out = interpreter::execute(*program, reference, e);
        REQUIRE_MESSAGE(out, (out ? "" : out.error().message));
        CHECK(package->entry()(&nm, &native) ==
              static_cast<uint32_t>(out->reason));
        CHECK(std::memcmp(&native, &reference, sizeof(native)) == 0);
        CHECK(nm.ee_cost_fp8 == im.ee_cost_fp8);
        CHECK(nc.calls == ic.calls);
        CHECK(nh.calls == ih.calls);
        CHECK(native.gpr[0] == 0);
        if (!fail_after) {
          CHECK(out->reason == interpreter::ExitReason::guest_fault);
          CHECK(uint64_t(native.gpr[8]) == 0);
          CHECK(uint64_t(native.gpr[9]) == 0xffffffff8000001cULL);
          CHECK(uint64_t(native.gpr[10]) == 0x8000021bu);
          CHECK(uint64_t(native.gpr[9] >> 64) == 0xdeadbeef00000009ULL);
          CHECK(nh.calls == (observer ? 20u : 0u));
        } else {
          CHECK(out->reason == interpreter::ExitReason::host_failure);
          CHECK(nc.calls == fail_after);
        }
      }
    }
}

#include "static_memory_specialization.hpp"
#include "stub/static_mapping.h"
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/SCCP.h>
#include <llvm/Transforms/Scalar/SROA.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
TEST_CASE("Compiled mapping decisions fold constants and preserve full address "
          "checks") {
  llvm::LLVMContext c;
  auto m = raw_stub(c);
  m->setDataLayout("e-p:64:64-i128:128");
  const std::array<ReEmotionMappingRangeV1, 3> ranges{
      {{0xfffff000, 0x1000, 0x1000, 1, 4, 0, 0},
       {0x1000, 0x20, 0x80, 3, 6, 0, 0},
       {0x2000, 0x10, 0, 2, 2, 0, 0}}};
  auto pair = aot::detail::specialize_static_memory(*m, ranges, "test");
  REQUIRE(pair.first != m->getFunction("reemotion_stub_guest_read_static_v1"));
  auto *map = m->getFunction("reemotion_map_specialized_test");
  REQUIRE(map);
  CHECK_FALSE(llvm::verifyModule(*m));
  llvm::LoopAnalysisManager loops;
  llvm::FunctionAnalysisManager fam;
  llvm::CGSCCAnalysisManager calls;
  llvm::ModuleAnalysisManager modules;
  llvm::PassBuilder pb;
  pb.registerLoopAnalyses(loops);
  pb.registerFunctionAnalyses(fam);
  pb.registerCGSCCAnalyses(calls);
  pb.registerModuleAnalyses(modules);
  pb.crossRegisterProxies(loops, fam, calls, modules);
  for (auto address :
       {0ULL, 0xfffULL, 0x1000ULL, 0x101fULL, 0x1020ULL, 0x2000ULL,
        0xfffff000ULL, 0xffffffffULL, 0xffffffffffffffffULL, 0x100001000ULL})
    for (unsigned width : {1u, 4u, 16u})
      for (unsigned access : {2u, 4u}) {
        llvm::IRBuilder<> b(c);
        auto *f = llvm::Function::Create(
            llvm::FunctionType::get(b.getInt64Ty(), false),
            llvm::GlobalValue::InternalLinkage, "probe", *m);
        b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", f));
        auto *out = b.CreateAlloca(b.getInt32Ty());
        b.CreateStore(b.getInt32(0xabcdef), out);
        auto *call =
            b.CreateCall(map, {llvm::ConstantPointerNull::get(b.getPtrTy()),
                               b.getInt32(0), b.getInt64(address),
                               b.getInt32(width), b.getInt32(access), out});
        b.CreateRet(b.CreateOr(
            b.CreateShl(b.CreateZExt(call, b.getInt64Ty()), 32),
            b.CreateZExt(b.CreateLoad(b.getInt32Ty(), out), b.getInt64Ty())));
        llvm::InlineFunctionInfo inlining;
        REQUIRE(llvm::InlineFunction(*call, inlining).isSuccess());
        llvm::FunctionPassManager passes;
        passes.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
        passes.addPass(llvm::SCCPPass());
        passes.addPass(llvm::InstCombinePass());
        passes.addPass(llvm::SimplifyCFGPass());
        passes.run(*f, fam);
        uint32_t offset = 0xabcdef;
        auto bank = reemotion_map_address(ranges.data(), ranges.size(), address,
                                          width, access, &offset);
        auto *ret = llvm::dyn_cast<llvm::ReturnInst>(
            f->getEntryBlock().getTerminator());
        REQUIRE(ret);
        auto *value = llvm::dyn_cast<llvm::ConstantInt>(ret->getReturnValue());
        REQUIRE(value);
        CHECK(value->getZExtValue() == ((uint64_t(bank) << 32) | offset));
      }
  auto overlap = ranges;
  overlap[1].address = overlap[0].address;
  CHECK(aot::detail::specialize_static_memory(*m, overlap, "overlap").first ==
        m->getFunction("reemotion_stub_guest_read_static_v1"));
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
  LoweringOptions options{LlvmOptimization::o3};
  options.target = HostTarget::aarch64;
  auto arm = reemotion::test::compile_object(fixture({0x8c820000}), options);
  REQUIRE_MESSAGE(arm, (arm ? "" : arm.error().message));
  REQUIRE(arm->size() > 20);
  CHECK((*arm)[18] == std::byte{183});
  CHECK((*arm)[19] == std::byte{0});
#endif
}

TEST_CASE(
    "Guest block source guards cover words once and retain loop admission") {
  const auto source = fixture({0x24040001, 0, 0x24840001, 0x1000fffc, 0});
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    LoweringOptions options;
    options.target = target;
    options.optimization = LlvmOptimization::none;
    const auto text = lower_module_to_llvm(source, options);
    REQUIRE(text);
    llvm::LLVMContext context;
    auto m = parse(*text, context);
    unsigned guards = 0, loop_guards = 0;
    for (auto &f : *m)
      for (auto &bb : f)
        for (auto &i : bb)
          if (auto *c = llvm::dyn_cast<llvm::CallInst>(&i))
            if (c->getCalledFunction() && c->getCalledFunction()->getName() ==
                                              "reemotion_stub_code_point_v1") {
              ++guards;
              const auto pc = llvm::cast<llvm::ConstantInt>(c->getArgOperand(5))
                                  ->getZExtValue();
              const auto count =
                  llvm::cast<llvm::ConstantInt>(c->getArgOperand(4))
                      ->getZExtValue();
              CHECK(llvm::cast<llvm::ConstantInt>(c->getArgOperand(10))
                        ->getZExtValue() == 1);
              CHECK(llvm::cast<llvm::ConstantInt>(c->getArgOperand(11))
                        ->getZExtValue() == pc);
              if (pc == 0x1000) {
                ++loop_guards;
                CHECK(count == 5);
                auto *words = llvm::dyn_cast<llvm::GlobalVariable>(
                    c->getArgOperand(3)->stripPointerCasts());
                REQUIRE(words);
                auto *data = llvm::cast<llvm::ConstantDataArray>(
                    words->getInitializer());
                CHECK(data->getNumElements() == 6);
                CHECK(data->getElementAsInteger(0) == 0x24040001);
                CHECK(data->getElementAsInteger(3) == 0x1000fffc);
                CHECK(data->getElementAsInteger(4) == 0);
                CHECK(std::distance(llvm::pred_begin(&bb),
                                    llvm::pred_end(&bb)) >= 2);
              } else {
                // The independently supported slot entry owns a second guard.
                CHECK(pc == 0x1010);
                CHECK(count == 1);
              }
            }
    CHECK(loop_guards == 1);
    CHECK(guards == 2);
  }
}

TEST_CASE("Code page facts cover fixed aliases and decline split or unreadable "
          "ranges") {
  for (unsigned variant = 0; variant < 6; ++variant) {
    CAPTURE(variant);
    const uint32_t pc = variant == 1   ? 0xa0001000u
                        : variant == 2 ? 0x70001000u
                                       : 0x1000u;
    auto source = fixture({0, 0x0000000d}, pc);
    source.image.regions[0].physical_address = 0x1000;
    auto plan = runtime::default_static_mapping_plan();
    auto &ranges = plan.stages[0].ranges;
    if (variant == 3) {
      auto tail = ranges[0];
      ranges[0].length = 0x1004;
      tail.address = tail.offset = 0x1004;
      tail.length -= 0x1004;
      ranges.push_back(tail);
    }
    if (variant == 4)
      ranges[0].flags = 4;
    if (variant == 5) {
      ranges[0].offset = 0x8000;
      ranges[0].length -= 0x8000;
    }
    llvm::LLVMContext context;
    auto raw = aot::detail::lower_ee_raw(source, context,
                                         {LlvmOptimization::none}, {}, &plan);
    REQUIRE_MESSAGE(raw, (raw ? "" : raw.error().message));
    unsigned found = 0;
    for (auto &function : **raw)
      for (auto &block : function)
        for (auto &instruction : block)
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction);
              call && call->getCalledFunction() &&
              call->getCalledFunction()->getName() ==
                  "reemotion_marker_code_v1" &&
              llvm::cast<llvm::ConstantInt>(call->getArgOperand(5))
                  ->equalsInt(pc)) {
            ++found;
            auto *proof = call->getMetadata("reemotion.code.physical");
            REQUIRE(proof);
            const auto bank =
                llvm::mdconst::extract<llvm::ConstantInt>(proof->getOperand(0))
                    ->getZExtValue();
            const auto offset =
                llvm::mdconst::extract<llvm::ConstantInt>(proof->getOperand(1))
                    ->getZExtValue();
            CHECK(bank == (variant == 3 || variant == 4 ? 0
                           : variant == 2               ? 2
                                                        : 1));
            CHECK(offset == (variant == 3 || variant == 4 ? 0
                             : variant == 5               ? 0x9000
                                                          : 0x1000));
          }
    CHECK(found == 1);
  }
}

TEST_CASE("Specialized code predicates share enclosing pages and keep exact "
          "block words") {
  for (bool fixed : {false, true}) {
    CAPTURE(fixed);
    // The first block and its delay slot cross 0x2000. Separate entry at the
    // slot and the following break share the second page's predicate.
    auto source = fixture({0x24040001, 0x10000001, 0, 0x0000000d}, 0x1ff8);
    llvm::LLVMContext context;
    auto raw = aot::detail::lower_ee_raw(source, context,
                                         {LlvmOptimization::none}, {});
    REQUIRE(raw);
    using Block = std::pair<std::uint64_t, std::uint64_t>;
    std::multiset<Block> counts;
    for (auto &f : **raw)
      for (auto &block : f)
        for (auto &i : block)
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
              call && call->getCalledFunction() &&
              call->getCalledFunction()->getName() ==
                  "reemotion_marker_code_v1") {
            counts.emplace(llvm::cast<llvm::ConstantInt>(call->getArgOperand(5))
                               ->getZExtValue(),
                           llvm::cast<llvm::ConstantInt>(call->getArgOperand(4))
                               ->getZExtValue());
            if (!fixed) {
              auto zero = llvm::ConstantAsMetadata::get(
                  llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 0));
              call->setMetadata("reemotion.code.physical",
                                llvm::MDNode::get(context, {zero, zero}));
            }
          }
    CHECK(counts.contains({0x1ff8, 3}));
    REQUIRE(aot::detail::run_ee_code_guard_pass(**raw, true));
    CHECK_FALSE(llvm::verifyModule(**raw));
    std::set<std::array<std::uint64_t, 3>> ranges;
    std::multiset<Block> observed;
    for (auto &f : **raw) {
      if (auto *range = f.getMetadata("reemotion.code.pages")) {
        REQUIRE(range->getNumOperands() == 3);
        std::array<std::uint64_t, 3> values{};
        for (unsigned i = 0; i < 3; ++i)
          values[i] =
              llvm::mdconst::extract<llvm::ConstantInt>(range->getOperand(i))
                  ->getZExtValue();
        ranges.insert(values);
        CHECK(f.arg_size() == 1);
        CHECK(f.hasFnAttribute(llvm::Attribute::NoInline));
        CHECK_FALSE(f.getArg(0)->hasNoAliasAttr());
      }
      if (!f.getName().starts_with("reemotion_lowered_m"))
        continue;
      for (auto &block : f)
        for (auto &i : block)
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
              call && call->getCalledFunction() &&
              call->getCalledFunction()->getName().starts_with(
                  "reemotion_stub_code_point_v1")) {
            auto pc = llvm::cast<llvm::ConstantInt>(call->getArgOperand(5))
                          ->getZExtValue();
            observed.emplace(
                pc, llvm::cast<llvm::ConstantInt>(call->getArgOperand(4))
                        ->getZExtValue());
          }
    }
    CHECK(observed == counts);
    const std::set<std::array<std::uint64_t, 3>> expected{{1, 0x1000, 0x2000},
                                                          {1, 0x2000, 0x1000}};
    CHECK(ranges == (fixed ? expected : decltype(expected){}));
  }
}

// Standalone compiler fixture: no product clock is linked into this executable.
extern "C" uint32_t reemotion_ee_intc_wait_v1(ReEmotionMachineV1 *) {
  return REEMOTION_HLE_HOST_FAILURE;
}

TEST_CASE(
    "INTC polling proof accepts only load mask NOP and empty-slot backedges") {
  for (unsigned variant = 0; variant < 8; ++variant) {
    std::vector<uint32_t> words{0x8d2a0000, 0x314a0200, 0, 0x1140fffc, 0};
    if (variant == 1)
      words[2] = 0x258c0001; // another register changes
    if (variant == 2)
      words[4] = 0x258c0001; // nonempty delay slot
    if (variant == 3)
      words[0] = 0x8d4a0000; // load destroys its own base
    if (variant == 4)
      words[1] = 0x314a0000; // zero mask never observes an event
    if (variant == 5)
      words[0] = 0x852a0000; // halfword MMIO is not B32
    if (variant == 6)
      words[3] = 0x1540fffc; // BNE is not a wait-for-set loop
    if (variant == 7)
      words.insert(words.begin(), {0x08000403, 0}); // foreign entry at mask
    ir::SourceImage image;
    for (auto word : words)
      for (unsigned n = 0; n < 4; ++n)
        image.bytes.push_back(std::byte(word >> (8 * n)));
    const auto size = unsigned(words.size() * 4);
    image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
    ir::CodeRange code{0x1000, size};
    auto source = ir::lift_image(std::move(image), 0x1000, {&code, 1});
    REQUIRE(source);
    auto text = lower_module_to_llvm(*source, {LlvmOptimization::o3});
    REQUIRE(text);
    CHECK((text->find("call i32 @reemotion_ee_intc_wait_v1") !=
           std::string::npos) == (variant == 0));
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
    if (variant == 0) {
      LoweringOptions cross{LlvmOptimization::o3};
      cross.target = HostTarget::aarch64;
      auto object = reemotion::test::compile_object(*source, cross);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      REQUIRE(object->size() > 20);
      CHECK((*object)[18] == std::byte{183});
    }
#endif
  }
}

extern "C" uint32_t reemotion_stub_intc_wait_v1(ReEmotionMachineV1 *, uint64_t,
                                                uint32_t);
extern "C" uint32_t reemotion_stub_gs_wait_v1(ReEmotionMachineV1 *, uint64_t,
                                              uint32_t, uint64_t);
TEST_CASE("GS polling proof admits passive B64 VBlank waits only") {
  for (unsigned variant = 0; variant < 11; ++variant) {
    std::vector<uint32_t> words{0xdd2a0000, 0x314a0008, 0, 0x1140fffc, 0};
    if (variant == 1)
      words[1] = 0x314a0002;
    if (variant == 2)
      words[1] = 0x314a0001; // another CSR bit
    if (variant == 3)
      words[1] = 0x314a000a; // combined flags
    if (variant == 4)
      words[2] = 0x258c0001; // changing body
    if (variant == 5)
      words[4] = 0x258c0001; // changing slot
    if (variant == 6)
      words[0] = 0xdd4a0000; // destroys address
    if (variant == 7)
      words[3] = 0x1540fffc; // wait-for-clear
    if (variant == 8)
      words[1] = 0x314b0008; // not the tested register
    if (variant == 9)
      words[0] = 0x912a0000; // not a B64 read
    if (variant == 10)
      words.insert(words.begin(), {0x08000403, 0});
    ir::SourceImage image;
    for (auto word : words)
      for (unsigned n = 0; n < 4; ++n)
        image.bytes.push_back(std::byte(word >> (8 * n)));
    const auto size = unsigned(words.size() * 4);
    image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
    ir::CodeRange code{0x1000, size};
    auto source = ir::lift_image(std::move(image), 0x1000, {&code, 1});
    REQUIRE(source);
    auto text = lower_module_to_llvm(*source, {LlvmOptimization::o3});
    REQUIRE(text);
    CHECK((text->find("call i32 @reemotion_ee_intc_wait_v1") !=
           std::string::npos) == (variant == 0));
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
    if (variant == 0) {
      LoweringOptions cross{LlvmOptimization::o3};
      cross.target = HostTarget::aarch64;
      auto object = reemotion::test::compile_object(*source, cross);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      REQUIRE(object->size() > 20);
      CHECK((*object)[18] == std::byte{183});
    }
#endif
  }
}
TEST_CASE("GS wait checks actual address predicate and interrupt readiness") {
  ReEmotionMachineV1 machine{};
  for (auto address : {UINT64_C(0x12001008), UINT64_C(0x10002010),
                       UINT64_C(0x12000000), UINT64_C(0x1000)})
    CHECK(reemotion_stub_gs_wait_v1(&machine, address, 1, 8) == 0);
  CHECK(reemotion_stub_gs_wait_v1(&machine, 0x12001000, 0, 8) == 0);
  for (auto mask :
       {UINT64_C(0), UINT64_C(1), UINT64_C(2), UINT64_C(10), UINT64_MAX})
    CHECK(reemotion_stub_gs_wait_v1(&machine, 0x12001000, 1, mask) == 0);
  for (auto mask : {UINT64_C(8)})
    CHECK(reemotion_stub_gs_wait_v1(&machine, 0x12001000, 1, mask) == 4);
  ReEmotionCop0StateV1 bank{};
  bank.status = REEMOTION_COP0_EIE | 1 | 0x400;
  machine.cop0 = &bank;
  machine.ee_interrupt_pending = 0x400;
  CHECK(reemotion_stub_gs_wait_v1(&machine, 0x12001000, 1, 8) == 0);
}
TEST_CASE(
    "Polling wait validates dynamic address edge and interrupt eligibility") {
  ReEmotionMachineV1 machine{};
  CHECK(reemotion_stub_intc_wait_v1(&machine, 0x1000f000, 0) == 0);
  CHECK(reemotion_stub_intc_wait_v1(&machine, 0x1000f010, 1) == 0);
  CHECK(reemotion_stub_intc_wait_v1(&machine, 0x1000, 1) == 0);
  CHECK(reemotion_stub_intc_wait_v1(&machine, 0x1000f000, 1) == 4);
  ReEmotionCop0StateV1 bank{};
  bank.status = REEMOTION_COP0_EIE | 1 | 0x400;
  machine.cop0 = &bank;
  machine.ee_interrupt_pending = 0x400;
  CHECK(reemotion_stub_intc_wait_v1(&machine, 0x1000f000, 1) == 0);
  bank.status &= ~1u;
  CHECK(reemotion_stub_intc_wait_v1(&machine, 0x1000f000, 1) == 4);
}

namespace {
std::uint64_t poll_test_accept{}, poll_test_limit{};
}
extern "C" uint32_t reemotion_ee_poll_wait_v1(ReEmotionMachineV1 *,
                                              uint64_t max,
                                              uint64_t *accepted) {
  poll_test_limit = max;
  *accepted = std::min(max, poll_test_accept);
  return 0;
}
extern "C" uint32_t reemotion_stub_poll_wait_v1(ReEmotionMachineV1 *,
                                                ReEmotionEeContextV1 *,
                                                uint64_t, uint32_t, uint32_t,
                                                uint32_t, uint32_t, uint64_t,
                                                uint64_t, uint64_t);
TEST_CASE("Bounded polling repairs counters without crossing callback or IRQ") {
  ReEmotionMachineV1 machine{};
  ReEmotionEeContextV1 cpu{};
  const auto high = static_cast<unsigned __int128>(0x123456789abcdef0ULL) << 64;
  cpu.gpr[7] = high | 3;
  cpu.gpr[2] = high | 3;
  poll_test_accept = 250;
  poll_test_limit = 0;
  CHECK(reemotion_stub_poll_wait_v1(&machine, &cpu, 0x10002010, 1, 7, 2, 6, 100,
                                    0xffffffff80004000ULL,
                                    0xffffffff80000000ULL) == 0);
  CHECK(poll_test_limit == 300);
  CHECK(cpu.gpr[7] == (high | 5));
  CHECK(cpu.gpr[2] == (high | 5));
  poll_test_accept = 9999;
  CHECK(reemotion_stub_poll_wait_v1(&machine, &cpu, 0x10002010, 1, 7, 2, 6, 100,
                                    0xffffffff80004000ULL,
                                    0xffffffff80000000ULL) == 0);
  CHECK(poll_test_limit == 100);
  CHECK(cpu.gpr[7] == (high | 6));
  poll_test_limit = 0;
  CHECK(reemotion_stub_poll_wait_v1(&machine, &cpu, 0x10002010, 1, 7, 2, 6, 100,
                                    0xffffffff80004000ULL,
                                    0xffffffff80000000ULL) == 0);
  CHECK(poll_test_limit == 0); // Callback boundary stays literal.
  cpu.gpr[7] = cpu.gpr[2] = high | 3;
  for (unsigned variant = 0; variant < 7; ++variant) {
    machine.cop0 = nullptr;
    machine.ee_interrupt_pending = 0;
    auto address = variant == 0 ? 0x10002000 : 0x10002010;
    if (variant == 2)
      cpu.gpr[2] = high | 4;
    if (variant == 3)
      cpu.gpr[7] = cpu.gpr[2] = high | UINT64_MAX;
    ReEmotionCop0StateV1 bank{};
    if (variant == 4) {
      cpu.gpr[7] = cpu.gpr[2] = high | 3;
      bank.status = REEMOTION_COP0_EIE | 1 | 0x400;
      machine.cop0 = &bank;
      machine.ee_interrupt_pending = 0x400;
    }
    poll_test_limit = 0;
    CHECK(reemotion_stub_poll_wait_v1(
              &machine, &cpu, address, variant != 1, 7, 2, 6, 100,
              variant == 5 ? 0x80000000ULL : 0xffffffff80004000ULL,
              variant == 6 ? 0 : 0xffffffff80000000ULL) == 0);
    CHECK(poll_test_limit == 0);
  }
}

TEST_CASE(
    "Wait-loop Pass proves bounded BUSY loops and rejects active effects") {
  // A generic SLTI/BNE/increment callback boundary followed by an IPU poll.
  // The callback path uses an external JAL, is never accelerated or elided.
  const std::vector<uint32_t> original{
      0x28421389, 0x14400004, 0x24e70001, 0x0c000800, 0,
      0x0000382d, 0x3c031000, 0x3c048000, 0x34632010, 0x34844000,
      0x8c620000, 0x3c058000, 0x00441024, 0x1045fff2, 0x00e0102d};
  for (unsigned variant = 0; variant < 11; ++variant) {
    auto words = original;
    if (variant == 1)
      words[8] = 0x34632020; // wrong MMIO register
    if (variant == 2)
      words[9] = 0x34840000; // ECD not tested
    if (variant == 3)
      words[10] = 0xac620000; // store is active work
    if (variant == 4)
      words[2] = 0x24e70002; // unsupported stride
    if (variant == 5)
      words[14] = 0x00e01021; // ADDU narrows B64 copy
    if (variant == 6)
      words[6] = 0x3c071000; // body changes counter
    if (variant == 7)
      words[10] = 0x84620000; // halfword MMIO
    if (variant == 8)
      words[0] = 0x28420000; // invalid bound
    if (variant == 9)
      words[11] = 0x24c60001; // external live register update
    if (variant == 10)
      words.insert(words.begin(), {0x0800040e, 0}); // foreign entry after read
    ir::SourceImage image;
    for (auto word : words)
      for (unsigned n = 0; n < 4; ++n)
        image.bytes.push_back(std::byte(word >> (8 * n)));
    const auto size = unsigned(words.size() * 4);
    image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
    ir::CodeRange range{0x1000, size};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    auto text = lower_module_to_llvm(*source, {LlvmOptimization::o3});
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    CHECK((text->find("call i32 @reemotion_ee_poll_wait_v1") !=
           std::string::npos) == (variant == 0));
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
    if (variant == 0) {
      LoweringOptions cross{LlvmOptimization::o3};
      cross.target = HostTarget::aarch64;
      auto object = reemotion::test::compile_object(*source, cross);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    }
#endif
  }
}

TEST_CASE(
    "Wait-loop Pass admits invariant incoming operands with dynamic guards") {
  for (unsigned variant = 0; variant < 5; ++variant) {
    std::vector<uint32_t> words{0x28420020, 0x14400004, 0x24840001, 0x0c000800,
                                0,          0x0000202d, 0x8e220000, 0x00501024,
                                0x1053fff7, 0x0080102d};
    if (variant == 1)
      words[6] = 0x8c420000; // copy destroys address
    if (variant == 2)
      words[7] = 0x00441024; // mask is changing counter
    if (variant == 3)
      words[8] = 0x1044fff7; // expected is changing counter
    if (variant == 4)
      words[7] = 0x00502024; // destroys another register
    ir::SourceImage image;
    for (auto word : words)
      for (unsigned n = 0; n < 4; ++n)
        image.bytes.push_back(std::byte(word >> (8 * n)));
    image.regions.push_back({0x1000, 40, 0, 40, 7, 4, 0x1000});
    ir::CodeRange range{0x1000, 40};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    auto text = lower_module_to_llvm(*source, {LlvmOptimization::o3});
    REQUIRE(text);
    CHECK((text->find("call i32 @reemotion_ee_poll_wait_v1") !=
           std::string::npos) == (variant == 0));
  }
}

TEST_CASE("Wait-loop Pass proves only a literal B64 command BUSY sign loop") {
  for (unsigned variant = 0; variant < 4; ++variant) {
    std::vector<uint32_t> words{0x28420020, 0x14400004, 0x24e70001,
                                0x0c000800, 0,          0x0000382d,
                                0xde060000, 0x04c0fff8, 0x00e0102d};
    if (variant == 1)
      words[6] = 0x8e060000; // B32 cannot observe bit63
    if (variant == 2)
      words[6] = 0xde070000; // changes the timeout counter
    if (variant == 3)
      words[7] = 0x04c1fff8; // nonbusy branch sense
    ir::SourceImage image;
    for (auto word : words)
      for (unsigned n = 0; n < 4; ++n)
        image.bytes.push_back(std::byte(word >> (8 * n)));
    image.regions.push_back({0x1000, 36, 0, 36, 7, 4, 0x1000});
    ir::CodeRange range{0x1000, 36};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    auto text = lower_module_to_llvm(*source, {LlvmOptimization::o3});
    REQUIRE(text);
    CHECK((text->find("call i32 @reemotion_ee_poll_wait_v1") !=
           std::string::npos) == (variant == 0));
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
    if (variant == 0) {
      LoweringOptions cross{LlvmOptimization::o3};
      cross.target = HostTarget::aarch64;
      auto object = reemotion::test::compile_object(*source, cross);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    }
#endif
  }
}

TEST_CASE("Memory specialization makes proven accesses direct in AOT views and "
          "retains dynamic unknowns") {
  const auto source = fixture({0x30847ff0, 0x8c820000, 0xac820010, 0x8ca30000});
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    LoweringOptions options{LlvmOptimization::ssa};
    options.target = target;
    options.module_output = LlvmModuleOutput::aot;
    auto text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    llvm::LLVMContext c;
    auto m = parse(*text, c);
    unsigned direct = 0, dynamic = 0;
    for (auto &f : *m)
      if (!f.isDeclaration())
        for (auto &i : llvm::instructions(f)) {
          direct += i.getMetadata("reemotion.memory.direct") != nullptr;
          dynamic += i.getMetadata("reemotion.memory") != nullptr;
        }
    CHECK(direct == 2);
    CHECK(dynamic == 1);
    options.optimization = LlvmOptimization::none;
    auto original = lower_module_to_llvm(source, options);
    REQUIRE(original);
    CHECK(original->find("!reemotion.memory.direct") == std::string::npos);
  }
}

TEST_CASE("Memory specialization native scalar and B128 accesses match literal "
          "bytes and interpretation") {
  struct Row {
    uint32_t load, store, width;
    uint64_t expected;
    bool wide;
  };
  const Row rows[] = {
      {0x80820000, 0xa0820010, 1, 0xffffffffffffff85ULL, false},
      {0x90820000, 0xa0820010, 1, 0x85, false},
      {0x84820000, 0xa4820010, 2, 0xfffffffffffff485ULL, false},
      {0x94820000, 0xa4820010, 2, 0xf485, false},
      {0x8c820000, 0xac820010, 4, 0xfffffffff012f485ULL, false},
      {0x9c820000, 0xac820010, 4, 0xf012f485, false},
      {0xdc820000, 0xfc820010, 8, 0xfedcba98f012f485ULL, false},
      {0x78820000, 0x7c820010, 16, 0xfedcba98f012f485ULL, true}};
  const std::array<uint8_t, 16> input{0x85, 0xf4, 0x12, 0xf0, 0x98, 0xba,
                                      0xdc, 0xfe, 1,    0x23, 0x45, 0x67,
                                      0x89, 0xab, 0xcd, 0xef};
  for (const auto &row : rows) {
    CAPTURE(row.width);
    CAPTURE(row.load);
    auto source = fixture({0x30847ff0, row.load, row.store});
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    std::array<ReEmotionEeContextV1, 2> cpus;
    std::array<uint64_t, 2> costs{};
    for (unsigned engine = 0; engine < 2; ++engine) {
      std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
      std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                  source.image.bytes.size());
      std::copy(input.begin(), input.end(), ram.begin() + 0x7ff0);
      std::fill_n(ram.begin() + 0x8000, 16, 0x5a);
      TestMemoryView view{ram.data()};
      auto &cpu = cpus[engine];
      cpu = syscall_context();
      cpu.state_features = 3;
      cpu.gpr[4] = 0xfeedbeefdead7ff0ULL;
      cpu.gpr[2] = ReEmotionB128(0x1122334455667788ULL) << 64;
      ReEmotionMachineV1 machine{&view,   nullptr, 0,       UINT64_MAX,
                                 nullptr, 0,       nullptr, 0};
      if (!engine)
        CHECK(package->entry()(&machine, &cpu) == 1);
      else {
        interpreter::Environment environment;
        environment.memory = &view;
        environment.machine = &machine;
        environment.mmio = {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
                            test_clock_v2};
        auto result = interpreter::execute(*program, cpu, environment);
        REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
        if (!result)
          return;
        CHECK(result->reason == interpreter::ExitReason::dispatch);
      }
      CHECK(uint64_t(cpu.gpr[2]) == row.expected);
      CHECK(uint64_t(cpu.gpr[2] >> 64) ==
            (row.wide ? 0xefcdab8967452301ULL : 0x1122334455667788ULL));
      for (unsigned i = 0; i < 16; ++i)
        CHECK(ram[0x8000 + i] == (i < row.width ? input[i] : 0x5a));
      costs[engine] = machine.ee_cost_fp8;
    }
    CHECK(std::memcmp(&cpus[0], &cpus[1], sizeof(cpus[0])) == 0);
    CHECK(costs[0] == costs[1]);
  }
}

TEST_CASE("Memory specialization retains alignment backing and CPU segment "
          "errors before effects") {
  for (bool kernel_alias : {false, true}) {
    auto source = kernel_alias ? fixture({0x3c04a000, 0x8c820000})
                               : fixture({0x30847fff, 0x8c820000});
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    TestMemoryView view{ram.data()};
    auto cpu = syscall_context();
    cpu.gpr[4] = 3;
    cpu.gpr[2] = 0x7788;
    ReEmotionCop0StateV1 cop0{};
    cop0.layout_id = REEMOTION_COP0_LAYOUT;
    cop0.status = 0x10; // User mode.
    ReEmotionMachineV1 machine{&view,   nullptr, 0,     UINT64_MAX,
                               nullptr, 0,       &cop0, 0};
    CHECK(package->entry()(&machine, &cpu) == 2);
    CHECK(cpu.gpr[2] == 0x7788);
    CHECK(cpu.pc == 0x1004);
    if (!kernel_alias) {
      cpu = syscall_context();
      cpu.gpr[4] = 0;
      cpu.gpr[2] = 0x7788;
      view.ram = nullptr;
      machine.ee_cost_fp8 = 0;
      CHECK(package->entry()(&machine, &cpu) == 4);
      CHECK(cpu.gpr[2] == 0x7788);
      CHECK(cpu.pc == 0x1004);
    }
  }
}

TEST_CASE(
    "Profiling retains memory provenance after O3 call argument promotion") {
  auto source = fixture(
      {0x8c820000, 0xac820100, 0x8c820004, 0xac820104, 0x8c820008, 0xac820108,
       0x8c82000c, 0xac82010c, 0x8c820010, 0xac820110, 0x8c820014, 0xac820114,
       0x8c820018, 0xac820118, 0x8c82001c, 0xac82011c, 0x8c820020, 0xac820120,
       0x8c820024, 0xac820124, 0x8c820028, 0xac820128, 0x8c82002c, 0xac82012c,
       0x8c820030, 0xac820130, 0x8c820034, 0xac820134, 0x8c820038, 0xac820138,
       0x8c82003c, 0xac82013c});
  LoweringOptions options{LlvmOptimization::o3};
  options.profiling = true;
  options.profiling_accesses = true;
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    options.target = target;
    auto text = lower_module_to_llvm(source, options);
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    llvm::LLVMContext c;
    auto m = parse(*text, c);
    bool read = false, write = false;
    for (auto &f : *m)
      if (!f.isDeclaration())
        for (auto &i : llvm::instructions(f))
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
              call && call->getCalledFunction() &&
              call->getCalledFunction()->getName() ==
                  "reemotion_profile_begin_v1") {
            auto kind = llvm::cast<llvm::ConstantInt>(call->getArgOperand(0))
                            ->getZExtValue();
            auto site = llvm::cast<llvm::ConstantInt>(call->getArgOperand(2))
                            ->getZExtValue();
            if (kind == (9 | (4 << 16))) {
              read = true;
              CHECK(site >= 0x1000);
              CHECK(site < 0x1100);
              CHECK((site & 7) == 0);
              CHECK(call->getArgOperand(1)->getType()->isIntegerTy(64));
            }
            if (kind == (10 | (4 << 16))) {
              write = true;
              CHECK(site >= 0x1000);
              CHECK(site < 0x1100);
              CHECK((site & 7) == 4);
            }
          }
    CHECK(read);
    CHECK(write);
  }
}

TEST_CASE(
    "Packed MMI lowers directly to portable LLVM vectors on both targets") {
  // Packed arithmetic, accumulator saturation/moves and shift state.
  for (const auto word : {0x71095108u, 0x710951c8u, 0x71095508u, 0x70005130u,
                          0x71000031u, 0x05180003u}) {
    const auto source = fixture({word});
    for (const auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
      LoweringOptions options{LlvmOptimization::o3};
      options.target = target;
      auto text = lower_module_to_llvm(source, options);
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext context;
      auto module = parse(*text, context);
      REQUIRE_FALSE(llvm::verifyModule(*module));
      for (auto &function : *module)
        for (auto &block : function)
          for (auto &instruction : block)
            if (auto *call = llvm::dyn_cast<llvm::CallBase>(&instruction))
              if (auto *callee = call->getCalledFunction()) {
                CHECK(callee->getName() != "reemotion_mmi_effect");
                CHECK(callee->getName() != "mmi_signed");
                CHECK(callee->getName() != "reemotion_stub_integer_v1");
              }
    }
  }
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
  const auto source =
      fixture({0x71095108, 0x71095409, 0x70005130, 0x71000031, 0x05180003});
  LoweringOptions cross{LlvmOptimization::o3};
  cross.target = HostTarget::aarch64; // The target CPU is Cortex-A55.
  auto object = reemotion::test::compile_object(source, cross);
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  REQUIRE(object->size() > 20);
  CHECK((*object)[18] == std::byte{183});
  CHECK((*object)[19] == std::byte{0});
#endif
}

TEST_CASE("Dynamic ordinary bank fast paths retain complete checked fallback "
          "semantics") {
  struct Pair {
    std::uint32_t load, store;
    unsigned width;
  };
  for (const auto row :
       {Pair{0x90820000, 0xa0a20000, 1}, Pair{0x94820000, 0xa4a20000, 2},
        Pair{0x8c820000, 0xaca20000, 4}, Pair{0xdc820000, 0xfca20000, 8},
        Pair{0x78820000, 0x7ca20000, 16}}) {
    auto source = fixture({row.load, row.store});
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = link_single_object(*object);
    REQUIRE(linked);
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE(package);
    auto program = interpreter::prepare(source);
    REQUIRE(program);
    for (unsigned scenario = 0; scenario < 22; ++scenario) {
      CAPTURE(row.width);
      CAPTURE(scenario);
      std::array<ReEmotionEeContextV1, 2> cpus;
      std::array<std::uint64_t, 2> costs{};
      std::array<std::array<std::uint8_t, 16>, 2> destination;
      for (unsigned engine = 0; engine < 2; ++engine) {
        std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
        std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                    source.image.bytes.size());
        for (unsigned i = 0; i < 16; ++i)
          ram[0x4000 + i] = 0xe0 + i;
        std::array<std::uint8_t, REEMOTION_STUB_SPR_BYTES> scratch{};
        for (unsigned i = 0; i < 16; ++i) {
          ram[ram.size() - 16 + i] = 0xa0 + i;
          scratch[0x100 + i] = 0xe0 + i;
          scratch[scratch.size() - 16 + i] = 0xa0 + i;
          scratch[0x200 + i] = 0x5a;
        }
        std::fill_n(ram.data() + 0x6000, 16, 0x5a);
        TestMemoryView view{ram.data()};
        view.scratchpad = scratch.data();
        auto &cpu = cpus[engine];
        cpu = syscall_context();
        cpu.state_features = 3;
        cpu.gpr[4] = 0x4000;
        cpu.gpr[5] = 0x6000;
        cpu.gpr[2] = (ReEmotionB128(0xaabbccddeeff0011ULL) << 64) | 0x1234;
        ReEmotionCop0StateV1 bank{};
        bank.layout_id = REEMOTION_COP0_LAYOUT;
        if (scenario == 1)
          cpu.gpr[4] = 0x100000000004000ULL;
        if (scenario == 2)
          cpu.gpr[4] = 0x02000000 - row.width + 1;
        if (scenario == 3)
          cpu.gpr[4] = 0x4001;
        if (scenario == 4)
          cpu.gpr[4] = 0xffffffff80004000ULL;
        if (scenario == 5)
          bank.status = 0x10; // Valid user low RAM.
        if (scenario == 6)
          bank.status = 0x18; // Reserved privilege mode.
        if (scenario == 7)
          bank.reserved[0] = 1;
        if (scenario == 8)
          view.reserved = 1;
        if (scenario == 9)
          view.ram = nullptr;
        if (scenario == 10)
          view.protected_count = 1;
        if (scenario >= 11 && scenario <= 13) {
          cpu.gpr[4] += scenario == 12 ? 0x30000000 : 0x20000000;
          cpu.gpr[5] += scenario == 11 ? 0x20000000 : 0x30000000;
        }
        const bool uses_scratch =
            (scenario >= 14 && scenario <= 18) || scenario == 21;
        if (uses_scratch) {
          cpu.gpr[4] = 0x70000100;
          cpu.gpr[5] = 0x70000200;
        }
        if (scenario == 15)
          cpu.gpr[4] = 0x70004000 - row.width;
        if (scenario == 16)
          cpu.gpr[4] = 0x70004000 - row.width + 1;
        if (scenario == 17)
          view.scratchpad = nullptr;
        if (scenario == 18)
          cpu.gpr[4] = 0xffffffff70000100ULL;
        if (scenario == 19 || scenario == 20) {
          cpu.gpr[4] = scenario == 19 ? 0x22000000 - row.width : 0x20004000;
          cpu.gpr[5] = 0x30006000;
        }
        if (scenario == 20 || scenario == 21)
          view.protected_count = 1;
        ReEmotionMachineV1 machine{&view,   nullptr, 0,     UINT64_MAX,
                                   nullptr, 0,       &bank, 0};
        if (!engine) {
          const auto reason = package->entry()(&machine, &cpu);
          if (scenario == 8 || scenario == 9)
            CHECK(reason == 4);
        } else {
          interpreter::Environment env{&view};
          env.machine = &machine;
          env.mmio = {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
                      test_clock_v2};
          auto result = interpreter::execute(*program, cpu, env);
          if (scenario == 8 || scenario == 9) {
            // Canonical execution rejects malformed backing before dispatch;
            // native entry must reject it with the same zero effects/cost.
            CHECK_FALSE(result);
          } else
            REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
        }
        costs[engine] = machine.ee_cost_fp8;
        std::copy_n(uses_scratch ? scratch.data() + 0x200 : ram.data() + 0x6000,
                    16, destination[engine].begin());
        if (scenario >= 11) {
          std::array<std::uint8_t, 16> expected;
          expected.fill(0x5a);
          // LQ deliberately aligns its effective address down to a QW.
          if (scenario <= 15 || scenario == 19 ||
              (scenario == 16 && row.width == 16))
            for (unsigned i = 0; i < row.width; ++i)
              expected[i] = scenario == 15 || scenario == 16 || scenario == 19
                                ? 0xa0 + 16 - row.width + i
                                : 0xe0 + i;
          CHECK(destination[engine] == expected);
        }
      }
      CHECK(std::memcmp(&cpus[0], &cpus[1], sizeof(cpus[0])) == 0);
      CHECK(costs[0] == costs[1]);
      CHECK(destination[0] == destination[1]);
    }
  }
}

TEST_CASE(
    "Native host return revokes captured RAM admission after owner changes") {
  // ORI r2,r0,1; BEQ r0,r0,0x100c; NOP; SW r2,0(r4).
  auto source = fixture({0x34020001, 0x10000001, 0, 0xac820000});
  auto object = reemotion::test::compile_object(source, {LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto corrupt = +[](ReEmotionMachineV1 *machine) -> std::uint32_t {
    const auto kind = *static_cast<unsigned *>(machine->clock_service);
    if (kind == 0)
      machine->cop0->reserved[0] = 1;
    if (kind == 1)
      machine->memory->reserved = 1;
    if (kind == 2)
      machine->memory->protected_count = 1;
    if (kind == 3) {
      static const ReEmotionProtectedRangeV0 range{};
      machine->memory->protected_ranges = &range;
    }
    if (kind == 4)
      machine->memory->ram = nullptr;
    machine->ee_next_boundary_fp8 = UINT64_MAX;
    return 0;
  };
  auto package = runtime::load_host_package(
      *linked, {reemotion_mmio_read_v1, reemotion_mmio_write_v1, corrupt});
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  if (!package)
    return;
  for (unsigned kind = 0; kind != 5; ++kind) {
    CAPTURE(kind);
    std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    TestMemoryView view{ram.data()};
    ReEmotionCop0StateV1 bank{};
    bank.layout_id = REEMOTION_COP0_LAYOUT;
    ReEmotionMachineV1 machine{&view, nullptr, 0, 1, &kind, 0, &bank, 0};
    auto cpu = syscall_context();
    cpu.gpr[4] = 0x4000;
    CHECK(package->entry()(&machine, &cpu) == 4);
    CHECK(std::uint64_t(cpu.gpr[2]) == 1);
    CHECK(cpu.pc == 0x100c);
    CHECK(machine.ee_cost_fp8 == 29); // ORI9 + BEQ11 + NOP9.
    CHECK(ram[0x4000] == 0);
  }
}

TEST_CASE(
    "Native admission rejects host Context storage inside guest backing") {
  auto source = fixture({0x34020001});
  auto object = reemotion::test::compile_object(source, {LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
  REQUIRE(package);
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  TestMemoryView view{ram.data()};
  ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
  const auto initial = syscall_context();
  auto *context = reinterpret_cast<ReEmotionEeContextV1 *>(
      (reinterpret_cast<std::uintptr_t>(ram.data() + 0x4000) +
       alignof(ReEmotionEeContextV1) - 1) &
      ~(std::uintptr_t(alignof(ReEmotionEeContextV1)) - 1));
  REQUIRE(reinterpret_cast<std::uintptr_t>(context) %
              alignof(ReEmotionEeContextV1) ==
          0);
  std::memcpy(context, &initial, sizeof(initial));
  CHECK(package->entry()(&machine, context) == 4);
  CHECK(std::memcmp(context, &initial, sizeof(initial)) == 0);
  CHECK(machine.ee_cost_fp8 == 0);
}

TEST_CASE("Native entry lookup admits sorted roots when the startup PC is not "
          "first") {
  auto source = fixture(
      {0x24020001, 0x10000001, 0, 0x24030002, 0x10000001, 0, 0x24040003, 0});
  source.entry_pc = 0x100c;
  auto object = reemotion::test::compile_object(source, {LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
  REQUIRE(package);
  TestMemoryView view{};
  for (const auto pc : {0x1000U, 0x100cU, 0x1018U}) {
    ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
    auto cpu = syscall_context();
    cpu.gpr[2] = cpu.gpr[3] = cpu.gpr[4] = 0;
    cpu.pc = pc;
    CHECK(package->entry()(&machine, &cpu) == 1);
    CHECK(std::uint64_t(cpu.gpr[2]) == (pc == 0x1000 ? 1 : 0));
    CHECK(std::uint64_t(cpu.gpr[3]) == (pc <= 0x100c ? 2 : 0));
    CHECK(std::uint64_t(cpu.gpr[4]) == 3);
    CHECK(machine.ee_cost_fp8 > 0);
  }
  for (const auto pc : {0xffcU, 0x1002U, 0x1020U}) {
    ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
    auto cpu = syscall_context();
    cpu.pc = pc;
    const auto before = cpu;
    CHECK(package->entry()(&machine, &cpu) == 1);
    CHECK(machine.ee_cost_fp8 == 0);
    CHECK(std::uint64_t(cpu.gpr[2]) == std::uint64_t(before.gpr[2]));
    CHECK(std::uint64_t(cpu.gpr[3]) == std::uint64_t(before.gpr[3]));
    CHECK(std::uint64_t(cpu.gpr[4]) == std::uint64_t(before.gpr[4]));
  }
}

TEST_CASE("Native admission rejects host control objects in guest RAM") {
  auto source = fixture({0x24020001});
  auto object = reemotion::test::compile_object(source, {LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
  REQUIRE(package);
  std::vector<std::uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  for (unsigned kind = 0; kind != 3; ++kind) {
    TestMemoryView view{ram.data()};
    ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
    auto *owner = &machine;
    if (kind == 0) {
      owner = reinterpret_cast<ReEmotionMachineV1 *>(ram.data() + 0x4000);
      std::memcpy(owner, &machine, sizeof(machine));
    } else if (kind == 1) {
      auto *inside =
          reinterpret_cast<ReEmotionMemoryViewV1 *>(ram.data() + 0x4000);
      std::memcpy(inside, &view, sizeof(*inside));
      machine.memory = inside;
    } else {
      ReEmotionCop0StateV1 bank{};
      bank.layout_id = REEMOTION_COP0_LAYOUT;
      machine.cop0 =
          reinterpret_cast<ReEmotionCop0StateV1 *>(ram.data() + 0x4000);
      std::memcpy(machine.cop0, &bank, sizeof(bank));
    }
    auto cpu = syscall_context();
    const auto before = cpu;
    CHECK(package->entry()(owner, &cpu) == 4);
    CHECK(std::memcmp(&cpu, &before, sizeof(cpu)) == 0);
    CHECK(owner->ee_cost_fp8 == 0);
  }
}

namespace {
ir::Module bitstream_fixture(bool literal = false, uint32_t base = 0x1000) {
  ir::SourceImage image;
  auto words = reemotion::aot::detail::bitstream_refill_words;
  if (literal)
    words[0] = 0x00803025; // OR instead of DADDU: same scalar copy.
  for (auto word : words)
    for (unsigned b = 0; b < 4; ++b)
      image.bytes.push_back(std::byte((word >> (8 * b)) & 255));
  const auto size = uint32_t(image.bytes.size());
  image.regions.push_back({base, size, 0, size, 7, 4, base});
  const ir::CodeRange range{base, size};
  auto module = ir::lift_image(std::move(image), base, {&range, 1});
  REQUIRE(module);
  return std::move(*module);
}
struct BitstreamClock {
  std::vector<uint64_t> costs;
  std::vector<std::array<uint8_t, 40>> states;
  uint64_t interval = UINT64_MAX;
  bool fail = false, mutate = false;
  static uint32_t advance(ReEmotionMachineV1 *m) {
    auto &c = *static_cast<BitstreamClock *>(m->clock_service);
    c.costs.push_back(m->ee_cost_fp8);
    std::array<uint8_t, 40> bytes{};
    std::memcpy(bytes.data(), m->memory->ram + 0x4000, bytes.size());
    c.states.push_back(bytes);
    if (c.mutate)
      m->memory->ram[0x8000] ^= 0x73;
    m->ee_next_boundary_fp8 =
        c.interval == UINT64_MAX ? UINT64_MAX : m->ee_cost_fp8 + c.interval;
    return c.fail ? 4 : 0;
  }
};
} // namespace
TEST_CASE(
    "Bitstream fusion preserves literal reservoir registers memory and cost") {
  for (const uint32_t entry_offset : {0u, 48u}) {
    CAPTURE(entry_offset);
    auto source = bitstream_fixture();
    auto literal = bitstream_fixture(true);
    source.entry_pc += entry_offset;
    literal.entry_pc += entry_offset;
    std::array<std::optional<runtime::HostPackage>, 2> packages;
    for (unsigned k = 0; k < 2; ++k) {
      auto object = reemotion::test::compile_object(k ? literal : source,
                                                    {LlvmOptimization::o3});
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      auto linked = link_single_object(*object);
      REQUIRE(linked);
      auto package = runtime::load_host_package(
          *linked, {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
                    BitstreamClock::advance});
      REQUIRE_MESSAGE(bool(package), (package ? "" : package.error().message));
      packages[k] = std::move(*package);
    }
    auto interpreted = interpreter::prepare(source);
    REQUIRE(interpreted);
    std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    for (unsigned trial = 0; trial != 180; ++trial) {
      CAPTURE(trial);
      const uint32_t initial_count = trial % 65;
      const uint64_t flush =
          trial % 10 == 0 ? UINT64_MAX
          : trial % 9 == 0
              ? (UINT64_C(3) << 32) + 1
              : std::array<uint64_t, 7>{0, 1, 7, 8, 16, 32, 64}[trial % 7];
      const uint32_t length = 1 + trial % 17;
      std::array<ReEmotionEeContextV1, 3> cpus;
      std::array<uint64_t, 3> costs{};
      std::array<std::array<uint8_t, 40>, 3> results;
      std::array<BitstreamClock, 2> native_clocks;
      const unsigned engines = trial >= 120 ? 2 : 3;
      for (unsigned engine = 0; engine != engines; ++engine) {
        std::fill_n(ram.data() + 0x4000, 40, 0);
        std::memcpy(ram.data() + 0x1000,
                    (engine == 1 ? literal : source).image.bytes.data(), 152);
        for (unsigned j = 0; j < length + 8; ++j)
          ram[0x8000 + j] = uint8_t(j * 73 + trial);
        auto store = [&](unsigned off, auto v) {
          std::memcpy(ram.data() + 0x4000 + off, &v, sizeof(v));
        };
        store(0, UINT64_C(0x3eab51d6f9870123));
        store(12, uint32_t(0x8000 + trial % length));
        store(16, initial_count);
        store(24, UINT64_C(0xfefefefecdcda123));
        const bool linear = trial % 3 == 0;
        store(32, linear ? uint32_t(0) : uint32_t(0x8000));
        store(36, linear ? UINT32_MAX : uint32_t(0x8000 + length));
        auto &cpu = cpus[engine];
        cpu = syscall_context();
        for (unsigned j = 1; j < 32; ++j)
          cpu.gpr[j] = (ReEmotionB128(0xaabb0000 + j) << 64) | (0x98760000 + j);
        cpu.gpr[4] = (cpu.gpr[4] & (ReEmotionB128(UINT64_MAX) << 64)) | 0x4000;
        cpu.gpr[5] = (cpu.gpr[5] & (ReEmotionB128(UINT64_MAX) << 64)) | flush;
        cpu.gpr[31] = 0x2000;
        cpu.pc = source.entry_pc;
        if (entry_offset) {
          auto low = [&](unsigned reg, uint64_t bits) {
            cpu.gpr[reg] =
                (cpu.gpr[reg] & (ReEmotionB128(UINT64_MAX) << 64)) | bits;
          };
          low(6, 0x4000);
          low(8, linear ? UINT64_MAX : 0x8000 + length);
          low(9, flush);
          low(10, UINT64_C(0xfefefefecdcda123));
        }
        TestMemoryView view{ram.data()};
        BitstreamClock clock;
        // Include exact boundaries, late clock completion and memory
        // observations.
        if (trial >= 60)
          clock.interval = 1 + trial % 139;
        if (trial >= 90)
          clock.mutate = true;
        if (trial >= 120)
          clock.fail = true;
        ReEmotionMachineV1 m{&view, nullptr, 0,
                             trial >= 120  ? (trial - 119) * 31
                             : trial >= 60 ? trial - 59
                                           : UINT64_MAX,
                             &clock};
        volatile int32_t dirty = 0;
        ReEmotionEeCodeStateV1 code{1, 0, 0, nullptr, nullptr, &dirty};
        if (trial % 7 == 3)
          code.manual = 1;
        if (trial % 7 == 4)
          dirty = 1;
        m.code = &code;
        if (engine < 2) {
          const auto status = packages[engine]->entry()(&m, &cpu);
          CHECK(status == (clock.fail && !clock.costs.empty() ? 4 : 1));
        } else {
          interpreter::Environment e;
          e.memory = &view;
          e.machine = &m;
          e.mmio = {reemotion_mmio_read_v1, reemotion_mmio_write_v1,
                    BitstreamClock::advance};
          auto result = interpreter::execute(*interpreted, cpu, e);
          REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
          CHECK(result->reason == interpreter::ExitReason::dispatch);
        }
        std::memcpy(results[engine].data(), ram.data() + 0x4000, 40);
        costs[engine] = m.ee_cost_fp8;
        CHECK(uint64_t(cpu.gpr[2] >> 64) == 0xaabb0002);
        // Native literal comparison captures each observer boundary too.
        if (engine < 2)
          native_clocks[engine] = std::move(clock);
        if (engine == 1) {
          CHECK(native_clocks[0].costs == native_clocks[1].costs);
          CHECK(native_clocks[0].states == native_clocks[1].states);
        }
      }
      for (unsigned k = 1; k < engines; ++k) {
        CAPTURE(k);
        // Native JR dispatch retains its captured target until the Runtime
        // dispatch bridge validates it. The interpreter has already completed
        // that bridge; compare its otherwise complete context after this known
        // representation difference, and assert both forms explicitly.
        auto native = cpus[0], other = cpus[k];
        if (k == 2) {
          CHECK(native.control_flags == 6);
          CHECK(native.captured_target == 0x2000);
          CHECK(other.control_flags == 0);
          CHECK(other.captured_target == 0);
          native.control_flags = 0;
          native.captured_target = 0;
        }
        CHECK(std::memcmp(&native, &other, sizeof(native)) == 0);
        CHECK(results[0] == results[k]);
        CHECK(costs[0] == costs[k]);
      }
    }
  }
}

TEST_CASE(
    "Bitstream fusion requires complete decoded pattern and ordinary mapping") {
  for (unsigned variant = 0; variant != 6; ++variant) {
    CAPTURE(variant);
    auto source =
        bitstream_fixture(variant == 1, variant == 2 ? 0x2000 : 0x1000);
    LoweringOptions o{LlvmOptimization::ssa};
    if (variant == 3)
      o.optimization = LlvmOptimization::none;
    if (variant == 4)
      o.profiling_accesses = true;
    if (variant == 5)
      source.instructions[16].source_encoding ^= 1;
    auto text = lower_module_to_llvm(source, o);
    if (variant == 5) {
      CHECK_FALSE(
          bool(text)); // Malformed IR is rejected before optional fusion.
      continue;
    }
    REQUIRE_MESSAGE(bool(text), (text ? "" : text.error().message));
    CHECK((text->find("bitstream.literal") != std::string::npos) ==
          (variant == 0 || variant == 2));
  }
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
  LoweringOptions cross{LlvmOptimization::o3};
  cross.target = HostTarget::aarch64;
  auto object = reemotion::test::compile_object(bitstream_fixture(), cross);
  REQUIRE_MESSAGE(bool(object), (object ? "" : object.error().message));
  REQUIRE(object->size() > 20);
  CHECK((*object)[18] == std::byte{183});
#endif
}

TEST_CASE(
    "Indirect callback candidates survive unrelated B64 argument copies") {
  // Materialize a candidate, then load the actual target from mutable RAM.
  // The candidate is a dispatch hint, never a constant/immutability promise.
  for (uint32_t copy : {0x0200202du, 0x0200202fu, 0x66040000u}) {
    CAPTURE(copy);
    const auto source =
        fixture({0x3c070000, copy, 0x24e71030, 0xdc870000, 0x00e0f809, 0,
                 0x24090063, 0x08000800, 0, 0, 0, 0, 0x2402002a, 0x03e00008, 0,
                 0, 0x24020011, 0x03e00008, 0});
#ifdef REEMOTION_TEST_AARCH64_TEMPLATE
    if (copy == 0x0200202d) {
      LoweringOptions cross{LlvmOptimization::o3};
      cross.target = HostTarget::aarch64;
      auto arm = reemotion::test::compile_object(source, cross);
      REQUIRE_MESSAGE(bool(arm), (arm ? "" : arm.error().message));
      REQUIRE(arm->size() > 20);
      CHECK((*arm)[18] == std::byte{183});
    }
#endif
    auto object =
        reemotion::test::compile_object(source, {LlvmOptimization::o3});
    REQUIRE_MESSAGE(bool(object), (object ? "" : object.error().message));
    auto linked = link_single_object(*object);
    REQUIRE(bool(linked));
    auto package = runtime::load_host_package(
        *linked,
        {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
    REQUIRE_MESSAGE(bool(package), (package ? "" : package.error().message));
    std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
    std::memcpy(ram.data() + 0x1000, source.image.bytes.data(),
                source.image.bytes.size());
    for (uint64_t target :
         {UINT64_C(0x1030), UINT64_C(0x1040), UINT64_C(0x100001030)}) {
      CAPTURE(target);
      std::memcpy(ram.data() + 0x4000, &target, 8);
      TestMemoryView view{ram.data()};
      auto cpu = syscall_context();
      cpu.gpr[16] = 0x4000;
      cpu.gpr[7] = ReEmotionB128(0xabcdef) << 64;
      cpu.gpr[9] = 0;
      ReEmotionMachineV1 machine{&view, nullptr, 0, UINT64_MAX};
      const auto result = package->entry()(&machine, &cpu);
      if (target == 0x1030) {
        CHECK(result == 1);
        CHECK(cpu.pc == 0x2000);
        CHECK(uint64_t(cpu.gpr[2]) == 42);
        CHECK(uint64_t(cpu.gpr[9]) == 99);
      } else {
        CHECK(result == (target == 0x1040 ? 1 : 2));
        CHECK(uint64_t(cpu.gpr[2]) == 1);
        CHECK(cpu.gpr[9] == 0);
        CHECK(cpu.captured_target == target);
      }
      CHECK(uint64_t(cpu.gpr[7]) == target);
      CHECK(uint64_t(cpu.gpr[7] >> 64) == 0xabcdef);
    }
  }
}

TEST_CASE(
    "EE live vector guard Pass honors text fallback and optimizes ThinLTO") {
  std::vector<uint32_t> words{0x64080014};
  words.insert(words.end(), 530, 0x654a0001);
  const auto loop = words.size();
  words.insert(words.end(), {0x72118008, 0x72539008, 0x721284c9, 0x7295a048,
                             0x725494a9, 0x6508ffff});
  const auto branch = words.size();
  words.push_back(0x15000000 | uint16_t(int(loop) - int(branch) - 1));
  words.push_back(0x25290001);
  ir::SourceImage image;
  for (auto word : words)
    for (unsigned byte = 0; byte < 4; ++byte)
      image.bytes.push_back(std::byte(word >> (byte * 8)));
  const auto size = uint32_t(image.bytes.size());
  image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
  ir::CodeRange range{0x1000, size};
  auto lifted = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(lifted);
  const auto &source = *lifted;
  auto inspect = [](const std::string &text) {
    llvm::LLVMContext c;
    auto m = parse(text, c);
    unsigned sites = 0;
    for (auto &f : *m)
      for (auto &i : llvm::instructions(f))
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (auto *callee = call->getCalledFunction();
              callee && callee->getName().ends_with(".vector_guard")) {
            ++sites;
            CHECK_FALSE(callee->isDeclaration());
            CHECK(callee->hasLocalLinkage());
            CHECK(callee->getCallingConv() == llvm::CallingConv::PreserveAll);
            CHECK(call->getCallingConv() == llvm::CallingConv::PreserveAll);
            CHECK_FALSE(callee->hasFnAttribute(llvm::Attribute::AlwaysInline));
          }
    return sites;
  };
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64})
    for (auto mode : {LlvmOptimization::o2, LlvmOptimization::o3}) {
      LoweringOptions options{mode};
      options.target = target;
      options.threads = 1;
      auto text = lower_module_to_llvm(source, options);
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      // This route retains loop Context accesses rather than vector PHIs.
      // The post-opt Pass must keep its conservative fallback here.
      CHECK(inspect(*text) == 0);
      auto units = compile_module_to_thinlto_llvm(source, options);
      REQUIRE_MESSAGE(units, (units ? "" : units.error().message));
      unsigned sites = 0;
      for (const auto &unit : *units)
        sites += inspect(unit);
      CHECK(sites > 0);
    }
}
