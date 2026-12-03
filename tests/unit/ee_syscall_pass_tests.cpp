#include "hle_mock.hpp"
#include "machine_test_entry.hpp"
#include "passes/pipeline.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/runtime/abi_constants.h"
#include "stub/ee_context_stub.h"
#include <cstring>
#include <doctest/doctest.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>

using namespace reemotion;
namespace {
// These synthetic LLVM CFGs isolate the proof from lifter/thread discovery.
// Helper bodies are inert; service execution is checked separately below.
struct Proof {
  llvm::LLVMContext context;
  llvm::Module module{"syscall-proof", context};
  llvm::IRBuilder<> b{context};
  llvm::Function *function;
  llvm::Value *local;
  llvm::FunctionCallee marker;
  Proof() {
    module.setDataLayout("e-p:64:64-i64:64-i128:128-n8:16:32:64-S128");
    auto *ptr = b.getPtrTy();
    marker = module.getOrInsertFunction(
        "reemotion_marker_syscall_v1",
        llvm::FunctionType::get(
            b.getInt32Ty(),
            {ptr, ptr, ptr, b.getInt32Ty(), b.getInt32Ty(), ptr}, false));
    auto helper = [&](const char *name, llvm::ArrayRef<llvm::Type *> args) {
      auto *f = llvm::Function::Create(
          llvm::FunctionType::get(b.getInt32Ty(), args, false),
          llvm::GlobalValue::InternalLinkage, name, module);
      b.SetInsertPoint(llvm::BasicBlock::Create(context, "body", f));
      b.CreateRet(b.getInt32(0));
    };
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  helper("reemotion_stub_hle_" #name "_v1", {ptr, ptr, ptr, ptr});
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
    helper("reemotion_stub_syscall_handoff_v1",
           {ptr, ptr, ptr, b.getInt32Ty(), ptr});
    function = llvm::Function::Create(
        llvm::FunctionType::get(b.getInt32Ty(), {ptr, b.getInt1Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "guest", module);
    b.SetInsertPoint(llvm::BasicBlock::Create(context, "start", function));
    local = b.CreateAlloca(
        llvm::ArrayType::get(b.getInt8Ty(), REEMOTION_EE_CONTEXT_BYTES));
  }
  llvm::Value *reg(unsigned r) {
    return b.CreateGEP(b.getInt8Ty(), local, b.getInt64(64 + 16 * r));
  }
  void put(unsigned r, uint64_t value) {
    b.CreateStore(llvm::ConstantInt::get(b.getInt128Ty(), value), reg(r));
  }
  llvm::CallInst *call(unsigned code = 0) {
    auto *selector =
        b.CreateTrunc(b.CreateLoad(b.getInt128Ty(), reg(3)), b.getInt32Ty());
    auto *site =
        b.CreateCall(marker, {function->getArg(0), local, function->getArg(0),
                              b.getInt32(code), selector, function->getArg(0)});
    site->setMetadata(
        "reemotion.syscall",
        llvm::MDNode::get(
            context, {llvm::ConstantAsMetadata::get(b.getInt32(0x1000)),
                      llvm::ConstantAsMetadata::get(b.getInt32(0)),
                      llvm::ConstantAsMetadata::get(b.getInt32(
                          static_cast<unsigned>(ps2::EeOpcode::SYSCALL)))}));
    return site;
  }
  unsigned named(llvm::StringRef name) {
    unsigned count = 0;
    for (auto &block : *function)
      for (auto &i : block)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
          if (call->getCalledFunction() &&
              call->getCalledFunction()->getName() == name)
            ++count;
    return count;
  }
  void run() {
    REQUIRE_FALSE(llvm::verifyModule(module));
    auto result = aot::detail::run_ee_syscall_specialization_pass(module);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK_FALSE(llvm::verifyModule(module));
    CHECK(module.getFunction("reemotion_marker_syscall_v1") == nullptr);
  }
};
} // namespace
TEST_CASE("Syscall Pass specializes every explicit HLE service") {
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  {                                                                            \
    Proof p;                                                                   \
    p.put(3, selector);                                                        \
    auto *action = p.call();                                                   \
    p.b.CreateRet(action);                                                     \
    p.run();                                                                   \
    CHECK(p.named("reemotion_stub_hle_" #name "_v1") == 1);                    \
    CHECK(p.named("reemotion_stub_syscall_handoff_v1") == 0);                  \
  }
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
}
TEST_CASE("Syscall selector proof joins all predecessors and loops") {
  for (unsigned variant = 0; variant < 5; ++variant) {
    Proof p;
    auto *left = llvm::BasicBlock::Create(p.context, "left", p.function);
    auto *right = llvm::BasicBlock::Create(p.context, "right", p.function);
    auto *join = llvm::BasicBlock::Create(p.context, "join", p.function);
    p.b.CreateCondBr(p.function->getArg(1), left, right);
    p.b.SetInsertPoint(left);
    p.put(3, 0x2f);
    p.b.CreateBr(join);
    p.b.SetInsertPoint(right);
    if (variant != 2)
      p.put(3, variant == 1 ? 0x45 : 0x2f);
    p.b.CreateBr(join);
    p.b.SetInsertPoint(join);
    if (variant == 3 || variant == 4) {
      auto *loop = llvm::BasicBlock::Create(p.context, "loop", p.function);
      auto *done = llvm::BasicBlock::Create(p.context, "done", p.function);
      p.b.CreateBr(loop);
      p.b.SetInsertPoint(loop);
      if (variant == 4)
        p.put(3, 0x45);
      p.b.CreateCondBr(p.function->getArg(1), done, loop);
      p.b.SetInsertPoint(done);
    }
    auto *action = p.call();
    p.b.CreateRet(action);
    p.run();
    const bool known = variant == 0 || variant >= 3;
    CHECK(p.named("reemotion_stub_syscall_handoff_v1") == unsigned(!known));
    if (known)
      CHECK(p.named(variant == 4 ? "reemotion_stub_hle_poll_sema_v1"
                                 : "reemotion_stub_hle_get_thread_id_v1") == 1);
  }
}
TEST_CASE("Syscall proof handles computed bits and explicit helper effects") {
  for (unsigned variant = 0; variant < 6; ++variant) {
    Proof p;
    p.put(5, 0x2f);
    auto *value = p.b.CreateTrunc(p.b.CreateLoad(p.b.getInt128Ty(), p.reg(5)),
                                  p.b.getInt32Ty());
    value = p.b.CreateAdd(value, p.b.getInt32(0));
    p.b.CreateStore(p.b.CreateSExt(value, p.b.getInt128Ty()), p.reg(3));
    if (variant == 1 || variant == 2 || variant == 3) {
      auto effect = p.module.getOrInsertFunction(
          "opaque",
          llvm::FunctionType::get(p.b.getVoidTy(), {p.b.getPtrTy()}, false));
      auto *call = p.b.CreateCall(effect, {p.local});
      if (variant != 1)
        call->setMetadata(
            "reemotion.gpr.effects",
            llvm::MDNode::get(p.context,
                              {llvm::ConstantAsMetadata::get(
                                  p.b.getInt32(variant == 2 ? 4 : 8))}));
    }
    if (variant == 4)
      p.put(3, 0x7fff);
    auto *action = p.call(variant == 5 ? 1 : 0);
    p.b.CreateRet(action);
    p.run();
    CHECK(p.named("reemotion_stub_hle_get_thread_id_v1") ==
          unsigned(variant == 0 || variant == 2));
    CHECK(p.named("reemotion_stub_syscall_handoff_v1") ==
          unsigned(variant != 0 && variant != 2));
  }
}
TEST_CASE("Direct HLE helpers preserve banks and transport scalar parameters") {
  TestMemoryView view{};
  ReEmotionMachineV1 machine{&view,   nullptr, 0,       UINT64_MAX,
                             nullptr, 0,       nullptr, 0};
  ReEmotionHleMachine mock{};
  machine.hle = &mock;
#define REEMOTION_HLE_SERVICE(service_code, name, count)                       \
  {                                                                            \
    ReEmotionEeContextV1 local{};                                              \
    ReEmotionEeContextV1 shared{};                                             \
    local.pc = 0x1040;                                                         \
    local.service_sequence = 10;                                               \
    local.context_id = 3;                                                      \
    local.lifecycle_generation = 7;                                            \
    for (unsigned r = 1; r < 32; ++r)                                          \
      local.gpr[r] = (ReEmotionB128(0x1234 + r) << 64) | (0x100 + r);          \
    local.lo0 = 0xfeed;                                                        \
    local.fpr[7] = 0xdeadbeef;                                                 \
    local.fcsr = 0x12345;                                                      \
    const auto before = local;                                                 \
    ReEmotionServiceReplyV1 reply{};                                           \
    mock = {};                                                                 \
    mock.action = service_code == 4 || service_code == 0x23 ? 5 : 0;           \
    CHECK(reemotion_stub_hle_##name##_v1(&machine, &local, &shared, &reply) == \
          mock.action);                                                        \
    CHECK(mock.calls == 1);                                                    \
    CHECK(mock.observed == nullptr);                                           \
    CHECK(mock.selector == service_code);                                      \
    CHECK(mock.argument == (count ? 0x104u : 0));                              \
    CHECK(local.pc == 0x1044);                                                 \
    CHECK(local.service_sequence == 11);                                       \
    CHECK(shared.service_sequence ==                                           \
          (service_code == 0x32 || service_code == 0x44 ? 11 : 0));            \
    for (auto r : shared.gpr)                                                  \
      CHECK(r == 0);                                                           \
    CHECK(local.lo0 == before.lo0);                                            \
    CHECK(local.fpr[7] == before.fpr[7]);                                      \
    CHECK(local.fcsr == before.fcsr);                                          \
    for (unsigned r = 0; r < 32; ++r)                                          \
      CHECK(local.gpr[r] ==                                                    \
            (r == 2 && service_code != 4 && service_code != 0x23               \
                 ? (before.gpr[r] & (~ReEmotionB128(0) << 64)) | UINT64_MAX    \
                 : before.gpr[r]));                                            \
  }
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
}
TEST_CASE(
    "Direct HLE outcomes preserve sequence delay control and shared CU bits") {
  for (unsigned variant = 0; variant < 8; ++variant) {
    TestMemoryView view{};
    ReEmotionHleMachine mock{};
    ReEmotionCop0StateV1 cop0{};
    cop0.status = 0x40000000;
    ReEmotionMachineV1 machine{&view,   &mock, 0,     UINT64_MAX,
                               nullptr, 0,     &cop0, 0};
    ReEmotionEeContextV1 local{};
    ReEmotionEeContextV1 shared{};
    local.pc = 0x1004;
    local.control_flags = 3;
    local.branch_pc = 0x1000;
    local.after_delay_pc = 0x1100;
    local.captured_target = 0x1100;
    local.service_sequence = variant == 7 ? UINT64_MAX : 9;
    local.state_features = REEMOTION_EE_COP1_ACCESS_BOUND |
                           REEMOTION_EE_COP1_ACCESS_ENABLED |
                           REEMOTION_EE_COP2_ACCESS_BOUND;
    local.gpr[2] = (ReEmotionB128(0x1234) << 64) | 12;
    if (variant == 1) {
      mock.progress = 0;
      mock.action = 3;
    }
    if (variant == 2)
      mock.defect = 1;
    if (variant == 3)
      mock.defect = 3;
    if (variant == 4)
      mock.action = 1;
    if (variant == 5)
      mock.progress = 2;
    if (variant == 6)
      mock.action = 4; // Completed effect remains committed.
    ReEmotionServiceReplyV1 reply;
    const auto action =
        reemotion_stub_hle_wait_sema_v1(&machine, &local, &shared, &reply);
    CHECK(action == (variant == 0 ? 0u : variant == 1 ? 3u : 4u));
    CHECK(mock.calls == unsigned(variant != 7));
    const bool completed = variant == 0 || variant == 6;
    CHECK(local.pc == (completed ? 0x1100u : 0x1004u));
    CHECK(local.service_sequence == (variant == 1   ? 9u
                                     : variant == 7 ? UINT64_MAX
                                                    : 10u));
    CHECK(local.gpr[2] ==
          ((ReEmotionB128(0x1234) << 64) | (completed ? UINT64_MAX : 12u)));
    CHECK(reemotion_stub_syscall_cost_v1(&reply, 80) == (completed ? 80u : 0u));
    if (completed) {
      CHECK(local.control_flags == 0);
      CHECK((local.state_features & REEMOTION_EE_COP1_ACCESS_ENABLED) == 0);
      CHECK((local.state_features & REEMOTION_EE_COP2_ACCESS_ENABLED) != 0);
    }
  }
}
TEST_CASE(
    "Direct wait merges idle callback sequence without publishing banks") {
  for (unsigned failure = 0; failure < 3; ++failure) {
    TestMemoryView view{};
    ReEmotionEeContextV1 local{}, shared{};
    local.pc = 0x1004;
    local.control_flags = 3;
    local.branch_pc = 0x1000;
    local.captured_target = 0x1080;
    local.service_sequence = 7;
    local.gpr[16] = 0x12345678;
    shared.gpr[16] = 0xabcdef;
    ReEmotionHleMachine mock{};
    mock.sequence = &shared.service_sequence;
    mock.callback_calls = 3;
    mock.action = failure ? 4 : 0;
    mock.progress = failure == 2 ? 0 : 1;
    ReEmotionMachineV1 machine{&view, &mock};
    ReEmotionServiceReplyV1 reply{};
    const auto action =
        reemotion_stub_hle_wait_sema_v1(&machine, &local, &shared, &reply);
    CHECK(action == (failure ? 4u : 0u));
    CHECK(local.service_sequence == 11);
    CHECK(shared.service_sequence == 11);
    CHECK(local.gpr[16] == 0x12345678);
    CHECK(shared.gpr[16] == 0xabcdef);
    CHECK(local.pc == (failure == 2 ? 0x1004u : 0x1080u));
    CHECK(local.control_flags == (failure == 2 ? 3u : 0u));
    CHECK(reply.progress == (failure == 2 ? 3u : 1u));
  }
}

TEST_CASE("Syscall proof indexes large CFG banks without losing joins") {
  for (bool conflict : {false, true}) {
    Proof p;
    p.put(3, 0x2f);
    // Separate dense indices and contiguous Banks must preserve every join.
    for (unsigned i = 0; i < 256; ++i) {
      auto *next = llvm::BasicBlock::Create(p.context, "next", p.function);
      p.b.CreateBr(next);
      p.b.SetInsertPoint(next);
      p.put(4, i);
    }
    auto *left = llvm::BasicBlock::Create(p.context, "left", p.function);
    auto *right = llvm::BasicBlock::Create(p.context, "right", p.function);
    auto *join = llvm::BasicBlock::Create(p.context, "join", p.function);
    p.b.CreateCondBr(p.function->getArg(1), left, right);
    p.b.SetInsertPoint(left);
    p.b.CreateBr(join);
    p.b.SetInsertPoint(right);
    p.put(3, conflict ? 0x45 : 0x2f);
    p.b.CreateBr(join);
    p.b.SetInsertPoint(join);
    p.b.CreateRet(p.call());
    p.run();
    CHECK(p.named("reemotion_stub_hle_get_thread_id_v1") ==
          unsigned(!conflict));
    CHECK(p.named("reemotion_stub_syscall_handoff_v1") == unsigned(conflict));
  }
}
