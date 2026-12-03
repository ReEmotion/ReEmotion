#include "passes/pipeline.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/runtime/profiling_abi.h"
#include <doctest/doctest.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/ValueSymbolTable.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Transforms/Utils/Cloning.h>

using namespace reemotion;
TEST_CASE(
    "IOP quota Pass computes literal cycle costs and validates all sites") {
  for (unsigned malformed : {0U, 1U, 2U, 3U, 4U, 5U}) {
    llvm::LLVMContext c;
    llvm::Module m("iop-quota", c);
    llvm::IRBuilder<> b(c);
    auto *ptr = b.getPtrTy();
    auto *u32 = b.getInt32Ty();
    auto *body = llvm::Function::Create(
        llvm::FunctionType::get(u32, {ptr, ptr, u32, u32}, false),
        llvm::GlobalValue::InternalLinkage, "reemotion_iop_compiled_v1", m);
    b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", body));
    b.CreateRet(b.getInt32(0));
    auto marker = m.getOrInsertFunction(
        "reemotion_marker_iop_quota_v1",
        llvm::FunctionType::get(u32, {ptr, ptr, u32}, false));
    auto *entry = llvm::Function::Create(
        llvm::FunctionType::get(u32, {ptr, ptr}, false),
        llvm::GlobalValue::ExternalLinkage, "reemotion_iop_m1_native_v1", m);
    b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", entry));
    // Ordinary instruction, MULT, DIV, branch and delay slot. Expected costs
    // are independent literals, not calculated by the policy under test.
    const unsigned words[] = {0x24020001, 0x00220018, 0x0022001a, 0x1000ffff,
                              0};
    const unsigned expected[] = {1, 8, 41, 1, 1};
    for (unsigned n = 0; n < 5; ++n) {
      auto *call = b.CreateCall(
          marker, {entry->getArg(0), entry->getArg(1), b.getInt32(words[n])});
      // Corrupt only the last site, so failure must not partially rewrite
      // earlier valid sites regardless of LLVM's use-list order.
      const bool bad = n == 4;
      auto *policy = b.getInt32(bad && malformed == 2 ? 2 : 1);
      auto *pc = b.getInt32(0x1000 + n * 4 + (bad && malformed == 3 ? 1 : 0));
      llvm::Metadata *word =
          llvm::ConstantAsMetadata::get(b.getInt32(words[n]));
      if (bad && malformed == 4)
        word = llvm::MDString::get(c, "not-an-instruction");
      if (bad && malformed == 5)
        word = llvm::ConstantAsMetadata::get(b.getInt64(words[n]));
      if (!(bad && malformed == 1))
        call->setMetadata(
            "reemotion.iop.quota",
            llvm::MDNode::get(c, {llvm::ConstantAsMetadata::get(policy),
                                  llvm::ConstantAsMetadata::get(pc), word}));
    }
    b.CreateRet(b.getInt32(0));
    auto result = aot::detail::run_iop_quota_pass(m);
    CHECK(bool(result) == !malformed);
    CHECK_FALSE(llvm::verifyModule(m));
    unsigned count = 0;
    for (auto &bb : *entry)
      for (auto &instruction : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction)) {
          if (malformed) {
            CHECK(call->getCalledFunction() == marker.getCallee());
          } else {
            CHECK(call->getCalledFunction() == body);
            CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(3))
                      ->getZExtValue() == expected[count]);
          }
          ++count;
        }
    CHECK(count == 5);
    if (!malformed) {
      CHECK_FALSE(m.getFunction("reemotion_marker_iop_quota_v1"));
      CHECK(aot::detail::run_iop_quota_pass(m));
    }
  }
}

TEST_CASE("Quota Pass consumes original metadata before optimization and "
          "rejects missing facts") {
  for (bool missing : {false, true}) {
    llvm::LLVMContext c;
    llvm::Module m("quota-pass", c);
    llvm::IRBuilder<> b(c);
    auto *ptr = b.getPtrTy();
    auto *u32 = b.getInt32Ty();
    auto *u64 = b.getInt64Ty();
    auto *helper = llvm::Function::Create(
        llvm::FunctionType::get(
            u32, {ptr, ptr, ptr, u64, u32, u32, u32, u32, u64}, false),
        llvm::GlobalValue::InternalLinkage, "reemotion_stub_quota_point_v1", m);
    b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", helper));
    b.CreateRet(b.getInt32(0));
    auto *cost =
        llvm::Function::Create(llvm::FunctionType::get(u64, {ptr, u64}, false),
                               llvm::GlobalValue::InternalLinkage,
                               "reemotion_stub_syscall_cost_v1", m);
    b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", cost));
    b.CreateRet(cost->getArg(1));
    auto marker = m.getOrInsertFunction(
        "reemotion_marker_quota_v1",
        llvm::FunctionType::get(b.getVoidTy(),
                                {ptr, ptr, ptr, ptr, u32, u32, u32, u32, u64},
                                false));
    auto *entry =
        llvm::Function::Create(llvm::FunctionType::get(u32, {ptr, ptr}, false),
                               llvm::GlobalValue::ExternalLinkage, "entry", m);
    b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", entry));
    auto *call = b.CreateCall(
        marker,
        {entry->getArg(0), entry->getArg(1), entry->getArg(1),
         llvm::ConstantPointerNull::get(ptr), b.getInt32(1), b.getInt32(0x1008),
         b.getInt32(0), b.getInt32(0), b.getInt64(0)});
    auto row = [&](ps2::EeOpcode op, unsigned key, unsigned pc) {
      return llvm::MDNode::get(
          c,
          {llvm::ConstantAsMetadata::get(b.getInt32(static_cast<unsigned>(op))),
           llvm::ConstantAsMetadata::get(b.getInt32(key)),
           llvm::ConstantAsMetadata::get(b.getInt32(pc))});
    };
    if (!missing)
      call->setMetadata(
          "reemotion.quota",
          llvm::MDNode::get(c, {row(ps2::EeOpcode::ADDIU, 1, 0x1000),
                                row(ps2::EeOpcode::LW, 2, 0x1004)}));
    b.CreateRet(b.getInt32(1));
    auto transformed = aot::detail::run_ee_quota_pass(m);
    CHECK(static_cast<bool>(transformed) == !missing);
    if (missing)
      continue;
    CHECK_FALSE(m.getFunction("reemotion_marker_quota_v1"));
    CHECK_FALSE(llvm::verifyModule(m));
    unsigned count = 0;
    for (auto &block : *entry)
      for (auto &i : block)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
            call && call->getCalledFunction() == helper) {
          ++count;
          CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(3))
                    ->getZExtValue() == 23);
        }
    CHECK(count == 1);
    CHECK(aot::detail::run_ee_quota_pass(
        m)); // No markers means no duplicate charge.
  }
}
TEST_CASE("Package Pass materializes LLVM facts and diagnoses malformed region "
          "metadata") {
  ir::SourceImage image;
  image.bytes.resize(4);
  image.regions.push_back({0x1000, 4, 0, 16, 7, 4, 0x1000});
  const ir::CodeRange code{0x1000, 4};
  auto source = ir::lift_image(std::move(image), 0x1000, {&code, 1});
  REQUIRE(source);
  auto text = aot::lower_module_to_llvm(*source, {aot::LlvmOptimization::none});
  REQUIRE(text);
  CHECK(text->find("reemotion_marker_quota_v1") == std::string::npos);
  for (unsigned malformed : {0U, 1U, 2U, 3U}) {
    llvm::LLVMContext context;
    llvm::SMDiagnostic diagnostic;
    auto module = llvm::parseAssemblyString(*text, diagnostic, context);
    REQUIRE(module);
    if (malformed == 1)
      module->getNamedMetadata("reemotion.regions")->clearOperands();
    if (malformed == 2)
      module->getOrInsertFunction(
          "reemotion_marker_quota_v1",
          llvm::FunctionType::get(llvm::Type::getVoidTy(context), false));
    if (malformed == 3)
      module->getOrInsertFunction(
          "reemotion_marker_iop_quota_v1",
          llvm::FunctionType::get(llvm::Type::getVoidTy(context), false));
    auto packed = aot::detail::run_package_metadata_pass(*module);
    CHECK(static_cast<bool>(packed) == !malformed);
    if (malformed)
      continue;
    auto *data = module->getGlobalVariable("reemotion_guest_initialization");
    REQUIRE(data);
    CHECK(data->getSection() == ".reemotion.guest");
    CHECK_FALSE(module->getGlobalVariable("reemotion_image_m1"));
    auto bytes = llvm::cast<llvm::ConstantDataArray>(data->getInitializer())
                     ->getRawDataValues();
    auto guest = runtime::parse_guest_image(
        {reinterpret_cast<const std::byte *>(bytes.data()), bytes.size()});
    REQUIRE(guest);
    CHECK(guest->regions[0].memory_size == 16);
    CHECK(guest->dependencies.size() == 1);
    CHECK(guest->bytes.size() == 4);
  }
}

#include "host_target.hpp"
#include "llvm_module.hpp"
TEST_CASE("Private Context alias scopes separate providers but retain CPU "
          "observers") {
  llvm::LLVMContext c;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    declare void @memory_provider(ptr)
    declare void @cpu_observer(ptr)
    define i32 @reemotion_lowered_m9_region_0(
        ptr %cpu, ptr %machine, ptr %frame, i32 %key, i128 %a, i128 %b) noinline {
    entry:
      %first = load i32, ptr %cpu
      call void @memory_provider(ptr %machine), !reemotion.memory !0
      %second = load i32, ptr %cpu
      call void @cpu_observer(ptr %cpu)
      %third = load i32, ptr %cpu
      %same = sub i32 %second, %first
      %different = add i32 %same, %third
      ret i32 %different
    }
    !0 = !{}
  )",
                                     error, c);
  REQUIRE(m);
  bool optimized = true;
  SUBCASE("Scoped non-observer facts") {}
  SUBCASE("None retains conservative calls") { optimized = false; }
  REQUIRE(aot::detail::partition_guest_functions(*m, optimized));
  REQUIRE_FALSE(llvm::verifyModule(*m));
  auto *f = m->getFunction("reemotion_lowered_m9_region_0");
  REQUIRE(f);
  CHECK_FALSE(f->getArg(0)->hasNoAliasAttr());
  unsigned loads = 0, providers = 0, observers = 0;
  llvm::MDNode *scope = nullptr;
  for (auto &bb : *f)
    for (auto &i : bb) {
      if (llvm::isa<llvm::LoadInst>(i)) {
        ++loads;
        auto *current = i.getMetadata(llvm::LLVMContext::MD_alias_scope);
        CHECK(bool(current) == optimized);
        if (current) {
          if (scope)
            CHECK(current == scope);
          scope = current;
        }
      }
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
        if (call->getCalledFunction()->getName() == "memory_provider") {
          ++providers;
          auto *current = call->getMetadata(llvm::LLVMContext::MD_noalias);
          CHECK(bool(current) == optimized);
          if (optimized)
            CHECK(current == scope);
        } else {
          ++observers;
          CHECK_FALSE(call->getMetadata(llvm::LLVMContext::MD_noalias));
        }
      }
    }
  CHECK(loads == 3);
  CHECK(providers == 1);
  CHECK(observers == 1);
  // Re-running partitioning must not duplicate an existing scope list.
  REQUIRE(aot::detail::partition_guest_functions(*m, optimized));
  if (optimized)
    CHECK(f->getEntryBlock().front().getMetadata(
              llvm::LLVMContext::MD_alias_scope) == scope);
  auto target = aot::detail::create_host_target(aot::LoweringOptions{}.target);
  REQUIRE(target);
  m->setDataLayout((*target)->createDataLayout());
  m->setTargetTriple((*target)->getTargetTriple());
  REQUIRE(
      aot::detail::optimize_module(*m, **target, aot::LlvmOptimization::o2));
  REQUIRE_FALSE(llvm::verifyModule(*m));
  // Only a proven non-observing provider can eliminate the second load. The
  // load after the real CPU observer must survive, including in optimized mode.
  loads = 0;
  for (auto &bb : *f)
    for (auto &i : bb)
      loads += llvm::isa<llvm::LoadInst>(i);
  CHECK(loads == (optimized ? 1 : 3));
}

TEST_CASE("Large guest CFG partitions retain captured values and bounded tail "
          "transfers") {
  llvm::LLVMContext c;
  llvm::Module m("partition", c);
  llvm::IRBuilder<> b(c);
  const char *name = "reemotion_lowered_m1";
  SUBCASE("EE regions") {}
  SUBCASE("IOP regions") { name = "reemotion_iop_m1_native_v1"; }
  auto *f = llvm::Function::Create(
      llvm::FunctionType::get(b.getInt32Ty(), {b.getPtrTy(), b.getPtrTy()},
                              false),
      llvm::GlobalValue::ExternalLinkage, name, m);
  std::vector<llvm::BasicBlock *> blocks;
  for (unsigned i = 0; i < 1100; ++i)
    blocks.push_back(llvm::BasicBlock::Create(c, "guest", f));
  b.SetInsertPoint(blocks[0]);
  if (f->getName().starts_with("reemotion_lowered_m"))
    b.CreateAlloca(llvm::StructType::create(c, {b.getInt32Ty()},
                                            "struct.ReEmotionEeContextV1"));
  auto *captured = b.CreateLoad(b.getInt32Ty(), f->getArg(0));
  for (unsigned i = 0; i < blocks.size(); ++i) {
    b.SetInsertPoint(blocks[i]);
    b.CreateStore(captured, f->getArg(1));
    if (i + 1 < blocks.size())
      b.CreateBr(blocks[i + 1]);
    else
      b.CreateRet(captured);
  }
  REQUIRE(aot::detail::partition_guest_functions(m));
  CHECK_FALSE(llvm::verifyModule(m));
  unsigned regions = 0, entry_clones = 0, tails = 0, owners = 0;
  for (auto &fn : m) {
    if (fn.getName().contains("_region_")) {
      ++regions;
      if (fn.getName().contains("_entry_")) {
        ++entry_clones;
        CHECK_FALSE(fn.hasFnAttribute(llvm::Attribute::NoInline));
        CHECK(fn.hasFnAttribute(llvm::Attribute::InlineHint));
      } else {
        CHECK(fn.hasFnAttribute(llvm::Attribute::NoInline));
      }
    }
    for (auto &bb : fn)
      for (auto &i : bb) {
        if (llvm::isa<llvm::AllocaInst>(i)) {
          CHECK(&fn == f);
          ++owners;
        }
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
            call && call->isMustTailCall())
          ++tails;
      }
  }
  CHECK(regions >= 3);
  if (f->getName().starts_with("reemotion_lowered_m"))
    CHECK(entry_clones > 0);
  CHECK(tails >= 2);
  CHECK(owners > 0);
  // A second pass must never outline already generated private regions.
  REQUIRE(aot::detail::partition_guest_functions(m));
  CHECK_FALSE(llvm::verifyModule(m));
}

TEST_CASE("EE partition keeps internal PHIs and owns a bounded loop Context") {
  for (unsigned scenario : {0u, 1u, 2u}) {
    const bool cross_entry = scenario == 1, multi_bank = scenario == 2;
    llvm::LLVMContext c;
    llvm::Module m("loop-ssa", c);
    m.setDataLayout("e-p:64:64-i128:128");
    llvm::IRBuilder<> b(c);
    auto *context = llvm::StructType::create(c, "struct.ReEmotionEeContextV1");
    context->setBody({llvm::ArrayType::get(b.getInt8Ty(), 832)});
    auto *f = llvm::Function::Create(
        llvm::FunctionType::get(b.getInt32Ty(), {b.getPtrTy(), b.getPtrTy()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "reemotion_lowered_m991", m);
    auto *entry = llvm::BasicBlock::Create(c, "entry", f);
    b.SetInsertPoint(entry);
    auto *cpu = b.CreateAlloca(context);
    std::vector<llvm::BasicBlock *> prefix;
    for (unsigned n = 0; n < 530; ++n)
      prefix.push_back(llvm::BasicBlock::Create(c, "prefix", f));
    auto *head = llvm::BasicBlock::Create(c, "loop.head", f);
    auto *body = llvm::BasicBlock::Create(c, "loop.body", f);
    auto *exit = llvm::BasicBlock::Create(c, "exit", f);
    auto *value = b.CreateLoad(b.getInt32Ty(), f->getArg(0), "incoming.value");
    b.CreateBr(prefix.front());
    for (unsigned n = 0; n < prefix.size(); ++n) {
      b.SetInsertPoint(prefix[n]);
      auto *next = n + 1 < prefix.size() ? prefix[n + 1] : head;
      b.CreateBr(next);
    }
    b.SetInsertPoint(head);
    auto *count = b.CreatePHI(b.getInt32Ty(), 2, "loop.count");
    count->addIncoming(value, prefix.back());
    b.CreateBr(body);
    b.SetInsertPoint(body);
    auto *internal = b.CreatePHI(b.getInt32Ty(), 1, "internal.value");
    internal->addIncoming(count, head);
    auto *next = b.CreateSub(internal, b.getInt32(1));
    b.CreateStore(next, b.CreateConstGEP1_64(b.getInt8Ty(), cpu, 320));
    if (multi_bank)
      b.CreateStore(next, b.CreateConstGEP1_64(b.getInt8Ty(), cpu, 576));
    count->addIncoming(next, body);
    b.CreateCondBr(b.CreateICmpNE(next, b.getInt32(0)), head, exit);
    b.SetInsertPoint(exit);
    b.CreateRet(next);
    if (cross_entry) {
      // Give the loop's body an independently selectable entry. Its PHI must
      // use frame recovery; the unmodified internal-only PHI remains in SSA.
      b.SetInsertPoint(prefix.front()->getTerminator());
      b.CreateCondBr(b.CreateICmpEQ(value, b.getInt32(17)), body, prefix[1]);
      prefix.front()->getTerminator()->eraseFromParent();
      internal->addIncoming(value, prefix.front());
    }
    REQUIRE_FALSE(llvm::verifyModule(m));
    REQUIRE(aot::detail::partition_guest_functions(m));
    REQUIRE_FALSE(llvm::verifyModule(m));
    auto *region = body->getParent();
    CHECK(region == head->getParent());
    CHECK(region->hasFnAttribute("reemotion.loop.context.candidate") ==
          !multi_bank);
    unsigned localized = 0;
    for (auto &copy : m)
      if (copy.getName().split("_entry_").first == region->getName() &&
          copy.hasFnAttribute("reemotion.local.context")) {
        ++localized;
        CHECK(llvm::any_of(copy.getEntryBlock(), [](const auto &i) {
          auto *a = llvm::dyn_cast<llvm::AllocaInst>(&i);
          return a && a->getName() == "loop.context";
        }));
        for (auto &bb : copy)
          for (auto &i : bb)
            if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
                call && call->isMustTailCall())
              CHECK(call->getArgOperand(0) == copy.getArg(0));
      }
    CHECK((localized > 0) == !multi_bank);
    CHECK(llvm::any_of(*body, [](const auto &i) {
            return llvm::isa<llvm::PHINode>(i) &&
                   i.getName() == "internal.value";
          }) == !cross_entry);
    for (auto &bb : *region)
      for (auto &i : bb)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
            call && call->isMustTailCall())
          CHECK(call->getArgOperand(0) == region->getArg(0));
  }
}

TEST_CASE("EE cross-region values retain scalar and vector parameter types") {
  llvm::LLVMContext c;
  llvm::Module m("typed-transfers", c);
  m.setDataLayout("e-p:64:64-i128:128");
  llvm::IRBuilder<> b(c);
  auto *context = llvm::StructType::create(c, "struct.ReEmotionEeContextV1");
  context->setBody({llvm::ArrayType::get(b.getInt8Ty(), 832)});
  auto *f = llvm::Function::Create(
      llvm::FunctionType::get(b.getInt32Ty(), {b.getPtrTy(), b.getPtrTy()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "reemotion_lowered_m992", m);
  std::vector<llvm::BasicBlock *> blocks;
  for (unsigned n = 0; n < 1100; ++n)
    blocks.push_back(llvm::BasicBlock::Create(c, "block", f));
  b.SetInsertPoint(blocks[0]);
  b.CreateAlloca(context);
  auto *scalar = b.CreateLoad(b.getInt32Ty(), f->getArg(0));
  auto *vector = b.CreateVectorSplat(4, scalar);
  for (unsigned n = 0; n < blocks.size(); ++n) {
    b.SetInsertPoint(blocks[n]);
    b.CreateStore(n < 800 ? vector : scalar, f->getArg(1));
    if (n + 1 < blocks.size())
      b.CreateBr(blocks[n + 1]);
    else
      b.CreateRet(scalar);
  }
  REQUIRE(aot::detail::partition_guest_functions(m));
  REQUIRE_FALSE(llvm::verifyModule(m));
  unsigned tails = 0, dead_vector_edges = 0;
  for (auto &function : m)
    if (function.getName().contains("_region_")) {
      REQUIRE(function.arg_size() >= 8);
      CHECK(function.getArg(6)->getType()->isIntegerTy(32));
      CHECK(llvm::isa<llvm::FixedVectorType>(function.getArg(7)->getType()));
      for (auto &i : llvm::instructions(function))
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
            call && call->isMustTailCall()) {
          ++tails;
          CHECK(call->getFunctionType() == function.getFunctionType());
          CHECK(call->getCallingConv() == llvm::CallingConv::PreserveNone);
          if (auto *zero =
                  llvm::dyn_cast<llvm::Constant>(call->getArgOperand(7));
              zero && zero->isNullValue())
            ++dead_vector_edges;
        }
    }
  CHECK(tails >= 2);
  CHECK(dead_vector_edges > 0);
}

TEST_CASE("Constant region entries remove only obsolete dispatcher PHI edges") {
  llvm::LLVMContext c;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    define preserve_nonecc i32 @reemotion_lowered_m7_region_0(
        ptr %cpu, ptr %machine, ptr %frame, i32 %key, i128 %r, i128 %unused) noinline {
    entry:
      switch i32 %key, label %bad [i32 1, label %a
                                  i32 2, label %b
                                  i32 3, label %b]
    a:
      %v = add i128 %r, 1
      br label %b
    b:
      %p = phi i128 [%r, %entry], [%r, %entry], [%v, %a]
      %out = trunc i128 %p to i32
      ret i32 %out
    bad:
      unreachable
    }
    define i32 @caller(ptr %p, i128 %r) {
      %a = call preserve_nonecc i32 @reemotion_lowered_m7_region_0(
          ptr %p, ptr %p, ptr %p, i32 1, i128 %r, i128 0)
      %b = call preserve_nonecc i32 @reemotion_lowered_m7_region_0(
          ptr %p, ptr %p, ptr %p, i32 2, i128 %r, i128 0)
      %c = add i32 %a, %b
      ret i32 %c
    }
  )",
                                     error, c);
  REQUIRE(m);
  REQUIRE_FALSE(llvm::verifyModule(*m));
  REQUIRE(aot::detail::partition_guest_functions(*m));
  REQUIRE_FALSE(llvm::verifyModule(*m));
  for (unsigned key : {1u, 2u}) {
    auto *copy = m->getFunction("reemotion_lowered_m7_region_0_entry_" +
                                std::to_string(key));
    REQUIRE(copy);
    unsigned phis = 0;
    for (auto &bb : *copy)
      for (auto &i : bb)
        if (auto *phi = llvm::dyn_cast<llvm::PHINode>(&i)) {
          ++phis;
          REQUIRE(phi->getNumIncomingValues() == 1);
          CHECK((phi->getIncomingBlock(0) == &copy->getEntryBlock()) ==
                (key == 2));
        }
    CHECK(phis == 1);
  }
}

TEST_CASE("Region partition spills reloads introduced while removing a "
          "dispatcher PHI") {
  llvm::LLVMContext c;
  llvm::Module m("phi-partition", c);
  llvm::IRBuilder<> b(c);
  auto *f = llvm::Function::Create(
      llvm::FunctionType::get(b.getInt32Ty(), {b.getPtrTy(), b.getPtrTy()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "reemotion_lowered_m2", m);
  auto *entry = llvm::BasicBlock::Create(c, "entry", f);
  auto *dispatch = llvm::BasicBlock::Create(c, "dispatch", f);
  auto *exit = llvm::BasicBlock::Create(c, "exit", f);
  b.SetInsertPoint(entry);
  b.CreateAlloca(llvm::StructType::create(c, {b.getInt32Ty()},
                                          "struct.ReEmotionEeContextV1"));
  auto *key = b.CreateLoad(b.getInt32Ty(), f->getArg(0));
  b.CreateBr(dispatch);
  b.SetInsertPoint(dispatch);
  auto *phi = b.CreatePHI(b.getInt32Ty(), 1);
  phi->addIncoming(key, entry);
  auto *sw = b.CreateSwitch(phi, exit);
  for (unsigned n = 0; n < 1100; ++n) {
    auto *target = llvm::BasicBlock::Create(c, "target", f);
    sw->addCase(b.getInt32(n), target);
    b.SetInsertPoint(target);
    b.CreateStore(phi, f->getArg(1));
    b.CreateRet(phi);
  }
  b.SetInsertPoint(exit);
  b.CreateRet(phi);
  REQUIRE(aot::detail::partition_guest_functions(m));
  CHECK_FALSE(llvm::verifyModule(m));
}

TEST_CASE("Partitioned dispatch preserves repeated PHI predecessor edges") {
  llvm::LLVMContext c;
  llvm::Module m("repeated-edges", c);
  llvm::IRBuilder<> b(c);
  auto *f = llvm::Function::Create(
      llvm::FunctionType::get(
          b.getInt32Ty(), {b.getPtrTy(), b.getPtrTy(), b.getInt32Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "reemotion_lowered_m3", m);
  auto *entry = llvm::BasicBlock::Create(c, "entry", f);
  auto *target = llvm::BasicBlock::Create(c, "target", f);
  b.SetInsertPoint(entry);
  b.CreateAlloca(llvm::StructType::create(c, {b.getInt32Ty()},
                                          "struct.ReEmotionEeContextV1"));
  auto *sw = b.CreateSwitch(f->getArg(2), target);
  b.SetInsertPoint(target);
  auto *phi = b.CreatePHI(b.getInt32Ty(), 1101);
  phi->addIncoming(f->getArg(2), entry);
  for (unsigned n = 0; n < 1100; ++n) {
    sw->addCase(b.getInt32(n), target);
    phi->addIncoming(f->getArg(2), entry);
  }
  b.CreateRet(phi);
  // Force the partition path without relying on the dispatch's destinations
  // to happen to be different blocks.
  for (unsigned n = 0; n < 513; ++n) {
    auto *unused = llvm::BasicBlock::Create(c, "unused", f);
    b.SetInsertPoint(unused);
    b.CreateRet(b.getInt32(n));
  }
  REQUIRE_FALSE(llvm::verifyModule(m));
  REQUIRE(aot::detail::partition_guest_functions(m));
  CHECK_FALSE(llvm::verifyModule(m));
}

TEST_CASE("Profiling Pass preserves musttail and balances branches without "
          "guest effects") {
  llvm::LLVMContext context;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    declare i32 @reemotion_ee_clock_v2(ptr)
    define i32 @reemotion_lowered_m42_region_7(ptr %p) {
      %v = call i32 @reemotion_ee_clock_v2(ptr %p)
      %c = icmp eq i32 %v, 0
      br i1 %c, label %tail, label %done
    tail:
      %r = musttail call i32 @reemotion_lowered_m42_region_8(ptr %p)
      ret i32 %r
    done:
      ret i32 %v
    }
    define i32 @reemotion_lowered_m42_region_8(ptr %p) { ret i32 1 }
  )",
                                     error, context);
  REQUIRE(m);
  REQUIRE(aot::detail::run_profiling_pass(*m));
  CHECK_FALSE(llvm::verifyModule(*m));
  CHECK(m->getFunction("reemotion_lowered_m42_region_7")->size() == 3);
  unsigned begins = 0, ends = 0, tails = 0;
  for (auto &f : *m)
    for (auto &b : f)
      for (auto &i : b)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
          const auto name = call->getCalledFunction()->getName();
          begins += name == "reemotion_profile_begin_v1";
          ends += name == "reemotion_profile_end_v1";
          if (call->isMustTailCall()) {
            ++tails;
            CHECK(llvm::isa<llvm::ReturnInst>(call->getNextNode()));
          }
        }
  CHECK(begins == 3);
  CHECK(ends == 4);
  CHECK(tails == 1);
  const auto instructions = m->getInstructionCount();
  CHECK(aot::detail::run_profiling_pass(*m));
  CHECK(m->getInstructionCount() == instructions);
  auto *bad = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(context), false),
      llvm::GlobalValue::ExternalLinkage, "bad", *m);
  m->getFunction("reemotion_profile_begin_v1")->setName("old_begin");
  bad->setName("reemotion_profile_begin_v1");
  CHECK_FALSE(aot::detail::run_profiling_pass(*m));
}

TEST_CASE("Profiling Pass retains the complete MMIO address as its identity") {
  llvm::LLVMContext context;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    declare i32 @reemotion_mmio_read_v1(ptr, i64, i32, ptr)
    define i32 @read(ptr %p, i64 %address, ptr %out) {
      %v = call i32 @reemotion_mmio_read_v1(ptr %p, i64 %address, i32 4, ptr %out)
      ret i32 %v
    }
  )",
                                     error, context);
  REQUIRE(m);
  REQUIRE(aot::detail::run_profiling_pass(*m));
  CHECK_FALSE(llvm::verifyModule(*m));
  auto *f = m->getFunction("read");
  CHECK(f->size() == 1);
  unsigned probes = 0;
  for (auto &b : *f)
    for (auto &i : b)
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i);
          call && call->getCalledFunction()->getName() ==
                      "reemotion_profile_begin_v1") {
        ++probes;
        CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(0))
                  ->getZExtValue() == 3);
        CHECK(call->getArgOperand(1) == f->getArg(1));
        CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(2))->isZero());
      }
  CHECK(probes == 1);
}

#include "region_gprs.hpp"
TEST_CASE(
    "Region GPR slots preserve partial writes, transfers and opaque barriers") {
  for (unsigned calls : {0u, 1u, 2u}) {
    llvm::LLVMContext c;
    llvm::SMDiagnostic error;
    auto m = llvm::parseAssemblyString(R"(
      declare void @runtime(ptr)
      define preserve_nonecc i32 @a(ptr %cpu, ptr %machine, ptr %frame, i32 %entry, i128 %v0, i128 %v1) {
        %p = getelementptr i8, ptr %cpu, i64 96
        %old = load i64, ptr %p
        store i32 7, ptr %p
        %hi = getelementptr i8, ptr %cpu, i64 104
        store i64 12345, ptr %hi
        %r = musttail call preserve_nonecc i32 @b(ptr %cpu, ptr %machine, ptr %frame, i32 0, i128 0, i128 0)
        ret i32 %r
      }
      define preserve_nonecc i32 @b(ptr %cpu, ptr %machine, ptr %frame, i32 %entry, i128 %v0, i128 %v1) {
        %p = getelementptr i8, ptr %cpu, i64 96
        %value = load i128, ptr %p
        %result = trunc i128 %value to i32
        ret i32 %result
      }
    )",
                                       error, c);
    REQUIRE(m);
    auto *a = m->getFunction("a");
    auto *b = m->getFunction("b");
    llvm::CallInst *tail = nullptr;
    for (auto &i : llvm::instructions(a))
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
        tail = call;
    REQUIRE(tail);
    for (unsigned n = 0; n < calls; ++n) {
      llvm::IRBuilder<> at(tail);
      at.CreateCall(m->getFunction("runtime"), {a->getArg(0)});
    }
    aot::detail::promote_region_gprs({a, b}, nullptr);
    CHECK_FALSE(llvm::verifyModule(*m));
    CHECK(tail->isMustTailCall());
    CHECK(llvm::isa<llvm::ReturnInst>(tail->getNextNode()));
    CHECK_FALSE(llvm::isa<llvm::ConstantInt>(tail->getArgOperand(4)));
    unsigned stores = 0, loads = 0, narrow = 0;
    for (auto &i : llvm::instructions(a)) {
      stores += llvm::isa<llvm::StoreInst>(i);
      loads += llvm::isa<llvm::LoadInst>(i);
      if (auto *st = llvm::dyn_cast<llvm::StoreInst>(&i))
        narrow += st->getValueOperand()->getType()->getIntegerBitWidth() < 128;
    }
    CHECK(stores == calls);
    CHECK(loads == calls);
    CHECK(narrow == (calls == 2 ? 2 : 0));
  }
}

TEST_CASE("Bounded loop grouping retains a distant backedge in one EE region") {
  for (unsigned loop_span : {0U, 768U, 2050U}) {
    llvm::LLVMContext c;
    llvm::Module m("regions", c);
    m.setDataLayout("e-p:64:64-i128:128");
    llvm::IRBuilder<> b(c);
    auto *context = llvm::StructType::create(c, "struct.ReEmotionEeContextV1");
    context->setBody({llvm::ArrayType::get(b.getInt8Ty(), 832)});
    auto *f = llvm::Function::Create(
        llvm::FunctionType::get(b.getInt32Ty(), {b.getPtrTy(), b.getPtrTy()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "reemotion_lowered_m9", m);
    auto *entry = llvm::BasicBlock::Create(c, "entry", f);
    b.SetInsertPoint(entry);
    b.CreateAlloca(context);
    auto *header = llvm::BasicBlock::Create(c, "loop.header", f);
    std::vector<llvm::BasicBlock *> blocks;
    for (unsigned n = 0; n < std::max(520U, loop_span); ++n)
      blocks.push_back(llvm::BasicBlock::Create(c, "filler", f));
    auto *body = llvm::BasicBlock::Create(c, "loop.body", f);
    auto *end = llvm::BasicBlock::Create(c, "end", f);
    b.CreateBr(blocks.front());
    for (unsigned n = 0; n < blocks.size(); ++n) {
      b.SetInsertPoint(blocks[n]);
      auto *branch = b.CreateBr(n + 1 < blocks.size() ? blocks[n + 1] : header);
      branch->setMetadata(
          "reemotion.atom",
          llvm::MDNode::get(c,
                            {llvm::ConstantAsMetadata::get(b.getInt64(n + 1)),
                             llvm::ConstantAsMetadata::get(b.getInt32(1))}));
    }
    b.SetInsertPoint(header);
    b.CreateBr(body);
    b.SetInsertPoint(body);
    b.CreateCondBr(b.CreateICmpEQ(f->getArg(1),
                                  llvm::ConstantPointerNull::get(b.getPtrTy())),
                   loop_span ? blocks.front() : header, end);
    b.SetInsertPoint(end);
    b.CreateRet(b.getInt32(0));
    REQUIRE(aot::detail::partition_guest_functions(m));
    CHECK_FALSE(llvm::verifyModule(m));
    CHECK((header->getParent() == body->getParent()) == (loop_span <= 2048));
    CHECK(header->getParent() != f);
    CHECK(header->getParent()->getCallingConv() ==
          llvm::CallingConv::PreserveNone);
    CHECK(header->getParent()->arg_size() == 6);
  }
}

TEST_CASE("Unknown region tail exits materialize without inserting a reload "
          "after musttail") {
  llvm::LLVMContext c;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    declare preserve_nonecc i32 @external(ptr,ptr,ptr,i32,i128,i128)
    define preserve_nonecc i32 @body(ptr %cpu,ptr %machine,ptr %frame,i32 %entry,i128 %v0,i128 %v1) {
      %p=getelementptr i8,ptr %cpu,i64 96
      %old=load i128,ptr %p
      store i32 7,ptr %p
      %hi=getelementptr i8,ptr %cpu,i64 104
      store i64 99,ptr %hi
      %result=musttail call preserve_nonecc i32 @external(ptr %cpu,ptr %machine,ptr %frame,i32 0,i128 0,i128 0)
      ret i32 %result
    }
  )",
                                     error, c);
  REQUIRE(m);
  auto *f = m->getFunction("body");
  aot::detail::promote_region_gprs({f}, nullptr);
  CHECK_FALSE(llvm::verifyModule(*m));
  unsigned writes = 0;
  for (auto &i : llvm::instructions(f))
    if (auto *st = llvm::dyn_cast<llvm::StoreInst>(&i)) {
      ++writes;
      CHECK(st->getValueOperand()->getType()->isIntegerTy(128));
    }
  CHECK(writes == 1);
}

TEST_CASE("Profiling includes the accelerated INTC clock boundary") {
  llvm::LLVMContext context;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    declare i32 @reemotion_ee_intc_wait_v1(ptr)
    define i32 @helper(ptr %p) {
      %v = call i32 @reemotion_ee_intc_wait_v1(ptr %p)
      ret i32 %v
    }
  )",
                                     error, context);
  REQUIRE(m);
  REQUIRE(aot::detail::run_profiling_pass(*m));
  unsigned begins = 0, ends = 0;
  for (auto &bb : *m->getFunction("helper"))
    for (auto &i : bb)
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
        const auto name = call->getCalledFunction()->getName();
        if (name == "reemotion_profile_begin_v1") {
          ++begins;
          CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(0))
                    ->getZExtValue() == REEMOTION_PROFILE_CLOCK);
        }
        ends += name == "reemotion_profile_end_v1";
      }
  CHECK(begins == 1);
  CHECK(ends == 1);
  CHECK_FALSE(llvm::verifyModule(*m));
}

TEST_CASE("Profiling memory events preserve the original PC address width and "
          "dynamic call") {
  llvm::LLVMContext context;
  llvm::SMDiagnostic error;
  auto m = llvm::parseAssemblyString(R"(
    declare i32 @reemotion_stub_guest_read_static_v1(ptr,ptr,i32,i64,i32,ptr)
    define i32 @reader(ptr %p,ptr %table,i64 %a,ptr %out) {
      %v=call i32 @reemotion_stub_guest_read_static_v1(ptr %p,ptr %table,i32 1,i64 %a,i32 4,ptr %out), !reemotion.memory.site !0
      ret i32 %v
    }
    !0=!{i32 1080424,i32 4,i32 0}
  )",
                                     error, context);
  REQUIRE(m);
  REQUIRE(aot::detail::run_profiling_pass(*m, true));
  CHECK_FALSE(llvm::verifyModule(*m));
  unsigned probes = 0, accesses = 0;
  for (auto &b : *m->getFunction("reader"))
    for (auto &i : b)
      if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
        auto name = call->getCalledFunction()->getName();
        accesses += name == "reemotion_stub_guest_read_static_v1";
        if (name == "reemotion_profile_begin_v1") {
          ++probes;
          CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(0))
                    ->getZExtValue() == (9 | (4 << 16)));
          CHECK(call->getArgOperand(1) == m->getFunction("reader")->getArg(2));
          CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(2))
                    ->getZExtValue() == 1080424);
        }
      }
  CHECK(probes == 1);
  CHECK(accesses == 1);
  const auto count = m->getInstructionCount();
  REQUIRE(aot::detail::run_profiling_pass(*m, true));
  CHECK(m->getInstructionCount() == count);
}

TEST_CASE(
    "Package helper profiling records only surviving selected helper bodies") {
  llvm::LLVMContext c;
  llvm::Module m("helper-profiling", c);
  llvm::IRBuilder<> b(c);
  auto *type = llvm::FunctionType::get(b.getInt32Ty(), false);
  auto make = [&](const char *name) {
    auto *f = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage,
                                     name, m);
    b.SetInsertPoint(llvm::BasicBlock::Create(c, "entry", f));
    b.CreateRet(b.getInt32(0));
    return f;
  };
  auto *helper = make("reemotion_stub_quota_events_slow_v1");
  auto *refill = make("reemotion_stub_bitstream_refill_v1");
  auto *unselected = make("reemotion_stub_read_static_v1");
  auto *native = make("reemotion_lowered_m1_region_2");
  REQUIRE(aot::detail::run_profiling_pass(m, false, {}, true));
  CHECK_FALSE(llvm::verifyModule(m));
  auto count = [](llvm::Function &f) {
    unsigned calls = 0;
    for (auto &block : f)
      for (auto &i : block)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
          ++calls;
          if (call->arg_size() == 3) {
            auto kind = llvm::cast<llvm::ConstantInt>(call->getArgOperand(0))
                            ->getZExtValue();
            CHECK((kind == 54 || kind == 55));
            CHECK(
                llvm::cast<llvm::ConstantInt>(call->getArgOperand(2))
                    ->getZExtValue() ==
                (f.getName() == "reemotion_stub_bitstream_refill_v1" ? 4 : 1));
          }
        }
    return calls;
  };
  CHECK(count(*helper) == 2);
  CHECK(count(*refill) == 3);
  CHECK(count(*unselected) == 0);
  CHECK(count(*native) == 0);
  REQUIRE(aot::detail::run_profiling_pass(m, false, {}, true));
  CHECK(count(*helper) == 2); // Idempotence.
  CHECK_FALSE(aot::detail::run_profiling_pass(m, true, {}, true));
  const std::uint32_t point = 0x1000;
  CHECK_FALSE(aot::detail::run_profiling_pass(m, false, {&point, 1}, true));
}

TEST_CASE(
    "EE quota fast-path Pass confines cold policy to the owned C boundary") {
  for (unsigned scenario = 0; scenario < 9; ++scenario) {
    INFO(scenario);
    llvm::LLVMContext c;
    llvm::SMDiagnostic diagnostic;
    auto m = llvm::parseAssemblyString(R"(
      declare i32 @reemotion_ee_clock_v2(ptr)
      define internal i32 @reemotion_stub_consume_boundary_v1(ptr %m) inlinehint {
      entry:
        %r = call i32 @reemotion_ee_clock_v2(ptr %m)
        ret i32 %r
      }
      define i32 @reemotion_stub_consume_v1(ptr %m, i64 %cost) inlinehint {
      entry:
        %ready = icmp ult i64 %cost, 9
        br i1 %ready, label %fast, label %slow
      fast:
        ret i32 0
      slow:
        %r = call i32 @reemotion_stub_consume_boundary_v1(ptr %m)
        ret i32 %r
      }
    )",
                                       diagnostic, c);
    REQUIRE(m);
    auto *fast = m->getFunction("reemotion_stub_consume_v1");
    auto *slow = m->getFunction("reemotion_stub_consume_boundary_v1");
    if (scenario == 1)
      slow->deleteBody();
    if (scenario == 2)
      slow->setLinkage(llvm::GlobalValue::ExternalLinkage);
    if (scenario == 3)
      slow->addFnAttr(llvm::Attribute::AlwaysInline);
    if (scenario == 4)
      fast->deleteBody();
    if (scenario == 5) {
      llvm::IRBuilder<> b(&*fast->getEntryBlock().getFirstInsertionPt());
      b.CreateCall(m->getFunction("reemotion_ee_clock_v2"), {fast->getArg(0)});
    }
    if (scenario == 6) {
      auto *call = llvm::cast<llvm::CallInst>(
          &*slow->getEntryBlock().getFirstInsertionPt());
      call->replaceAllUsesWith(llvm::ConstantInt::get(call->getType(), 0));
      call->eraseFromParent();
    }
    if (scenario == 7 || scenario == 8) {
      auto *caller = scenario == 7
                         ? llvm::Function::Create(
                               fast->getFunctionType(),
                               llvm::GlobalValue::ExternalLinkage, "other", *m)
                         : fast;
      if (scenario == 7)
        llvm::BasicBlock::Create(c, "entry", caller);
      llvm::IRBuilder<> b(&caller->getEntryBlock());
      if (scenario == 8)
        b.SetInsertPoint(&*caller->getEntryBlock().getFirstInsertionPt());
      auto *call = b.CreateCall(slow, {caller->getArg(0)});
      if (scenario == 7)
        b.CreateRet(call);
    }
    std::string before;
    llvm::raw_string_ostream out(before);
    m->print(out, nullptr);
    const auto result = aot::detail::run_ee_quota_fast_path_pass(*m);
    CHECK(bool(result) == (scenario == 0 || scenario == 2));
    if (scenario != 0 && scenario != 2) {
      std::string after;
      llvm::raw_string_ostream text(after);
      m->print(text, nullptr);
      CHECK(before ==
            after); // Rejection cannot leave partially changed policy.
      continue;
    }
    CHECK(slow->hasLocalLinkage());
    CHECK(slow->hasFnAttribute(llvm::Attribute::Cold));
    CHECK(slow->hasFnAttribute(llvm::Attribute::NoInline));
    CHECK_FALSE(slow->hasFnAttribute(llvm::Attribute::InlineHint));
    CHECK(fast->hasFnAttribute(llvm::Attribute::InlineHint));
    CHECK_FALSE(fast->hasFnAttribute(llvm::Attribute::AlwaysInline));
    CHECK_FALSE(fast->hasFnAttribute(llvm::Attribute::NoInline));
    CHECK_FALSE(llvm::verifyModule(*m));
    CHECK(aot::detail::run_ee_quota_fast_path_pass(*m));
  }
  llvm::LLVMContext c;
  llvm::Module empty("no-ee-seed", c);
  CHECK(aot::detail::run_ee_quota_fast_path_pass(empty));
}

TEST_CASE(
    "EE vector guard copies preserve bounded private chains and fallback") {
  for (unsigned scenario = 0; scenario < 13; ++scenario) {
    llvm::LLVMContext c;
    llvm::SMDiagnostic diagnostic;
    auto m = llvm::parseAssemblyString(R"(
      target triple = "x86_64-unknown-linux-gnu"
      define i32 @reemotion_map_address(i32 %v) {
        %r = add i32 %v, 1
        ret i32 %r
      }
      define i32 @reemotion_stub_code_check_v1(i32 %v) {
        %r = call i32 @reemotion_map_address(i32 %v)
        ret i32 %r
      }
      declare void @other()
      define <4 x i32> @reemotion_lowered_m1(<4 x i32> %a, i32 %count) {
      entry:
        br label %loop
      loop:
        %v = phi <4 x i32> [ %a, %entry ], [ %next, %loop ]
        %n = phi i32 [ %count, %entry ], [ %left, %loop ]
        %next = add <4 x i32> %v, <i32 1, i32 2, i32 3, i32 4>
        %check = call i32 @reemotion_stub_code_check_v1(i32 %n)
        %left = sub i32 %n, 1
        %again = icmp ugt i32 %left, 0
        br i1 %again, label %loop, label %exit
      exit:
        ret <4 x i32> %next
      }
      define i32 @ordinary(i32 %n) {
        %r = call i32 @reemotion_stub_code_check_v1(i32 %n)
        ret i32 %r
      }
    )",
                                       diagnostic, c);
    REQUIRE(m);
    auto *owner = m->getFunction("reemotion_lowered_m1");
    auto *guard = m->getFunction("reemotion_stub_code_check_v1");
    auto *map = m->getFunction("reemotion_map_address");
    auto *loop = &*std::next(owner->begin());
    if (scenario == 1) {
      llvm::IRBuilder<> b(loop->getTerminator());
      b.CreateCall(m->getFunction("other")); // Unknown loop call.
    }
    if (scenario == 2)
      guard->deleteBody(); // A ThinLTO declaration cannot be cloned.
    if (scenario == 3) {
      // Vector value is needed only on exit, not by loop arithmetic.
      auto *next = llvm::cast<llvm::Instruction>(
          owner->getValueSymbolTable()->lookup("next"));
      next->replaceAllUsesWith(&loop->front());
      next->eraseFromParent();
      llvm::cast<llvm::PHINode>(&loop->front())
          ->setIncomingValue(1, &loop->front());
    }
    if (scenario == 4)
      m->setTargetTriple(llvm::Triple("riscv64-unknown-linux-gnu"));
    if (scenario == 5) {
      // Oversized transitive leaf rejects the complete owner atomically.
      llvm::IRBuilder<> b(map->getEntryBlock().getTerminator());
      for (unsigned i = 0; i < 1025; ++i)
        b.CreateAlloca(b.getInt32Ty());
    }
    if (scenario == 6)
      m->setTargetTriple(llvm::Triple("aarch64-unknown-linux-gnu"));
    if (scenario == 7)
      owner->setName("reemotion_iop_m1");
    if (scenario == 8)
      map->deleteBody();
    if (scenario == 11) {
      guard->setCallingConv(llvm::CallingConv::Fast);
      map->setCallingConv(llvm::CallingConv::Fast);
      for (auto &f : *m)
        for (auto &i : llvm::instructions(f))
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
            if (call->getCalledFunction() == guard ||
                call->getCalledFunction() == map)
              call->setCallingConv(llvm::CallingConv::Fast);
    }
    if (scenario == 9 || scenario == 10) {
      // Distinguish the function-count bound from the total IR-size bound.
      const unsigned count = scenario == 9 ? 9 : 6;
      for (unsigned n = 0; n < count; ++n) {
        auto *f = llvm::Function::Create(
            guard->getFunctionType(), llvm::GlobalValue::InternalLinkage,
            "reemotion_stub_code_pages_v1_budget_" + std::to_string(n), *m);
        llvm::IRBuilder<> b(llvm::BasicBlock::Create(c, "entry", f));
        if (scenario == 10)
          for (unsigned i = 0; i < 800; ++i)
            b.CreateAlloca(b.getInt32Ty());
        b.CreateRet(b.getInt32(0));
        b.SetInsertPoint(loop->getTerminator());
        b.CreateCall(f, {b.getInt32(0)});
      }
    }
    if (scenario == 12) {
      // Exhaust the module budget across several individually eligible owners.
      // A second invocation must not give rejected owners a fresh budget.
      for (unsigned n = 0; n < 5; ++n) {
        auto *g = llvm::Function::Create(
            guard->getFunctionType(), llvm::GlobalValue::InternalLinkage,
            "reemotion_stub_code_pages_v1_global_" + std::to_string(n), *m);
        llvm::IRBuilder<> b(llvm::BasicBlock::Create(c, "entry", g));
        for (unsigned i = 0; i < 900; ++i)
          b.CreateAlloca(b.getInt32Ty());
        b.CreateRet(b.getInt32(0));
        llvm::ValueToValueMapTy values;
        auto *extra = llvm::CloneFunction(owner, values);
        extra->setName("reemotion_lowered_m_extra_" + std::to_string(n));
        for (auto &i : llvm::instructions(extra))
          if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i))
            if (call->getCalledFunction() == guard)
              call->setCalledFunction(g);
      }
    }
    REQUIRE_FALSE(llvm::verifyModule(*m));
    REQUIRE(aot::detail::run_ee_vector_call_pass(*m));
    const bool selected =
        scenario == 0 || scenario == 6 || scenario == 11 || scenario == 12;
    auto *copy = m->getFunction("reemotion_stub_code_check_v1.vector_guard");
    auto *leaf = m->getFunction("reemotion_map_address.vector_guard");
    CHECK(bool(copy) == selected);
    CHECK(bool(leaf) == selected);
    const auto original =
        scenario == 11 ? llvm::CallingConv::Fast : llvm::CallingConv::C;
    CHECK(guard->getCallingConv() == original);
    CHECK(map->getCallingConv() == original);
    if (copy && leaf) {
      CHECK(copy->hasLocalLinkage());
      CHECK(leaf->hasLocalLinkage());
      CHECK(copy->getCallingConv() == llvm::CallingConv::PreserveAll);
      CHECK(leaf->getCallingConv() == llvm::CallingConv::PreserveAll);
      CHECK_FALSE(copy->hasFnAttribute(llvm::Attribute::AlwaysInline));
      auto *call = llvm::cast<llvm::CallInst>(&copy->getEntryBlock().front());
      CHECK(call->getCalledFunction() == leaf);
      CHECK(call->getCallingConv() == llvm::CallingConv::PreserveAll);
      auto *ordinary = llvm::cast<llvm::CallInst>(
          &m->getFunction("ordinary")->getEntryBlock().front());
      CHECK(ordinary->getCalledFunction() == guard);
      CHECK(ordinary->getCallingConv() == original);
    }
    const auto functions = m->size();
    CHECK(aot::detail::run_ee_vector_call_pass(*m));
    CHECK(m->size() == functions); // Repeated optimization cannot nest copies.
    CHECK_FALSE(llvm::verifyModule(*m));
  }
}
