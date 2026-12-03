#include "passes/pipeline.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/static_mapping.hpp"
#include <doctest/doctest.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>

namespace {
using namespace reemotion;
struct MemoryPassFixture {
  llvm::LLVMContext context;
  llvm::Module module{"memory-proof", context};
  llvm::IRBuilder<> b{context};
  llvm::Function *entry, *read, *write;
  llvm::Value *table;
  unsigned count{};
  MemoryPassFixture() {
    module.setDataLayout("e-p:64:64-i128:128");
    auto *ptr = b.getPtrTy();
    read = llvm::Function::Create(
        llvm::FunctionType::get(
            b.getInt32Ty(),
            {ptr, ptr, b.getInt32Ty(), b.getInt64Ty(), b.getInt32Ty(), ptr},
            false),
        llvm::GlobalValue::ExternalLinkage,
        "reemotion_stub_guest_read_static_v1", module);
    write = llvm::Function::Create(
        llvm::FunctionType::get(b.getInt32Ty(),
                                {ptr, ptr, b.getInt32Ty(), b.getInt64Ty(),
                                 b.getInt32Ty(), b.getInt64Ty(),
                                 b.getInt64Ty()},
                                false),
        llvm::GlobalValue::ExternalLinkage,
        "reemotion_stub_guest_write_static_v1", module);
    module.getOrInsertFunction(
        "reemotion_ee_address_status",
        llvm::FunctionType::get(b.getInt32Ty(),
                                {ptr, b.getInt64Ty(), b.getInt32Ty()}, false));
    module.getOrInsertFunction(
        "reemotion_mmio_read_v1",
        llvm::FunctionType::get(
            b.getInt32Ty(), {ptr, b.getInt64Ty(), b.getInt32Ty(), ptr}, false));
    module.getOrInsertFunction(
        "reemotion_mmio_write_v1",
        llvm::FunctionType::get(b.getInt32Ty(),
                                {ptr, b.getInt64Ty(), b.getInt32Ty(),
                                 b.getInt64Ty(), b.getInt64Ty()},
                                false));
    entry = llvm::Function::Create(
        llvm::FunctionType::get(
            b.getInt32Ty(), {ptr, b.getInt64Ty(), ptr, b.getInt1Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "entry", module);
    b.SetInsertPoint(llvm::BasicBlock::Create(context, "entry", entry));
    const auto plan = runtime::default_static_mapping_plan();
    use(plan.stages[0].ranges);
  }
  void use(std::span<const ReEmotionMappingRangeV1> ranges) {
    auto *type = llvm::StructType::get(context, {b.getInt32Ty(), b.getInt32Ty(),
                                                 b.getInt32Ty(), b.getInt32Ty(),
                                                 b.getInt32Ty(), b.getInt32Ty(),
                                                 b.getInt32Ty()});
    llvm::SmallVector<llvm::Constant *, 16> rows;
    for (const auto &r : ranges)
      rows.push_back(llvm::ConstantStruct::get(
          type, {b.getInt32(r.address), b.getInt32(r.length),
                 b.getInt32(r.offset), b.getInt32(r.bank), b.getInt32(r.flags),
                 b.getInt32(r.cache), b.getInt32(r.owner)}));
    auto *data =
        llvm::ConstantArray::get(llvm::ArrayType::get(type, rows.size()), rows);
    table = new llvm::GlobalVariable(module, data->getType(), true,
                                     llvm::GlobalValue::PrivateLinkage, data,
                                     "mapping");
    count = ranges.size();
  }
  llvm::CallInst *access(llvm::Value *address, unsigned width = 4,
                         bool storing = false) {
    auto *call =
        storing ? b.CreateCall(write,
                               {entry->getArg(0), table, b.getInt32(count),
                                address, b.getInt32(width),
                                b.getInt64(UINT64_MAX), b.getInt64(UINT64_MAX)})
                : b.CreateCall(read,
                               {entry->getArg(0), table, b.getInt32(count),
                                address, b.getInt32(width), entry->getArg(2)});
    call->setMetadata("reemotion.memory", llvm::MDNode::get(context, {}));
    call->setMetadata("reemotion.gpr.effects",
                      llvm::MDNode::get(context, llvm::ConstantAsMetadata::get(
                                                     b.getInt32(0))));
    return call;
  }
  void finish(llvm::Value *value) {
    b.CreateRet(value);
    REQUIRE_FALSE(llvm::verifyModule(module, &llvm::errs()));
    auto result = aot::detail::run_ee_memory_specialization_pass(module);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    REQUIRE_FALSE(llvm::verifyModule(module, &llvm::errs()));
  }
  unsigned direct() {
    unsigned n = 0;
    for (auto &i : llvm::instructions(entry))
      n += i.getMetadata("reemotion.memory.direct") != nullptr;
    return n;
  }
  unsigned dynamic() {
    unsigned n = 0;
    for (auto &i : llvm::instructions(entry))
      n += i.getMetadata("reemotion.memory") != nullptr;
    return n;
  }
  llvm::AllocaInst *cpu() {
    auto *type =
        llvm::StructType::create(context, "struct.ReEmotionEeContextV1");
    type->setBody({llvm::ArrayType::get(b.getInt8Ty(),
                                        offsetof(ReEmotionEeContextV1, gpr)),
                   llvm::ArrayType::get(b.getInt128Ty(), 32)});
    return b.CreateAlloca(type);
  }
  llvm::Value *reg(llvm::Value *cpu, unsigned n) {
    return b.CreateConstGEP1_64(b.getInt8Ty(), cpu,
                                offsetof(ReEmotionEeContextV1, gpr) + n * 16);
  }
};
} // namespace

TEST_CASE("Memory Pass proves full extents and keeps unknown or invalid "
          "accesses dynamic") {
  for (auto address :
       {UINT64_C(0x1000), UINT64_C(0xa0001000), UINT64_C(0xffffffffa0001000),
        UINT64_C(0x70000010), UINT64_C(0x11000000), UINT64_C(0x11004000),
        UINT64_C(0x1fffffc), UINT64_C(0x1fffffe), UINT64_C(0x2000000),
        UINT64_C(0x100001000), UINT64_C(0xffffffff00001000)}) {
    MemoryPassFixture f;
    f.finish(f.access(f.b.getInt64(address)));
    const bool accepted = address == 0x1000 || address == 0xa0001000 ||
                          address == 0xffffffffa0001000 ||
                          address == 0x70000010 || address == 0x11000000 ||
                          address == 0x11004000 || address == 0x1fffffc;
    CHECK(f.direct() == unsigned(accepted));
    CHECK(f.dynamic() == unsigned(!accepted));
  }
  MemoryPassFixture f;
  f.finish(f.access(f.entry->getArg(1)));
  CHECK(f.direct() == 0);
  CHECK(f.dynamic() == 1);
}
TEST_CASE("Memory Pass proves masked and dominating checked ranges without a "
          "speculative RAM arm") {
  for (bool checked : {false, true}) {
    MemoryPassFixture f;
    llvm::Value *address = f.entry->getArg(1);
    if (checked) {
      auto *accepted = llvm::BasicBlock::Create(f.context, "in.range", f.entry);
      auto *rejected = llvm::BasicBlock::Create(f.context, "outside", f.entry);
      f.b.CreateCondBr(f.b.CreateICmpULE(address, f.b.getInt64(0x1fffffc)),
                       accepted, rejected);
      f.b.SetInsertPoint(rejected);
      f.b.CreateRet(f.b.getInt32(9));
      f.b.SetInsertPoint(accepted);
    } else
      address = f.b.CreateAnd(address, f.b.getInt64(0x7fff));
    f.finish(f.access(address));
    CHECK(f.direct() == 1);
    CHECK(f.dynamic() == 0);
    // Alignment remains a checked runtime condition for this unknown low bit.
    unsigned alignment = 0;
    for (auto &i : llvm::instructions(f.entry))
      if (auto *op = llvm::dyn_cast<llvm::BinaryOperator>(&i);
          op && op->getOpcode() == llvm::Instruction::And)
        if (auto *c = llvm::dyn_cast<llvm::ConstantInt>(op->getOperand(1));
            c && c->equalsInt(3))
          ++alignment;
    CHECK(alignment == 1);
  }
}
TEST_CASE("Memory Pass respects mapping offsets permissions and stage-specific "
          "backing") {
  MemoryPassFixture f;
  const ReEmotionMappingRangeV1 ram{0x4000, 0x100, 0x80, 1, 6, 2, UINT32_MAX};
  const ReEmotionMappingRangeV1 spr{0x4000, 0x100, 0x100, 2, 4, 2, UINT32_MAX};
  f.use({&ram, 1});
  f.access(f.b.getInt64(0x4000));
  f.use({&spr, 1});
  f.access(f.b.getInt64(0x4000));
  auto *last = f.access(f.b.getInt64(0x4000), 4, true);
  f.finish(last);
  CHECK(f.direct() == 2);
  CHECK(f.dynamic() == 1); // The last stage is read-only.
  std::vector<int64_t> offsets;
  for (auto &i : llvm::instructions(f.entry))
    if (i.getMetadata("reemotion.memory.direct")) {
      auto *load = llvm::cast<llvm::LoadInst>(&i);
      int64_t at = 0;
      llvm::GetPointerBaseWithConstantOffset(load->getPointerOperand(), at,
                                             f.module.getDataLayout());
      offsets.push_back(at);
    }
  CHECK((offsets == std::vector<int64_t>{0x80, 0x100}));
}
TEST_CASE("Memory Pass forwards Context facts through joins and kills writes "
          "and unknown calls") {
  for (unsigned mode : {0u, 1u, 2u, 3u}) {
    MemoryPassFixture f;
    auto *cpu = f.cpu();
    auto *pointer = f.reg(cpu, 4);
    f.b.CreateStore(llvm::ConstantInt::get(f.b.getInt128Ty(), 0x1000), pointer);
    auto *left = llvm::BasicBlock::Create(f.context, "left", f.entry);
    auto *right = llvm::BasicBlock::Create(f.context, "right", f.entry);
    auto *joined = llvm::BasicBlock::Create(f.context, "joined", f.entry);
    f.b.CreateCondBr(f.entry->getArg(3), left, right);
    f.b.SetInsertPoint(left);
    f.b.CreateBr(joined);
    f.b.SetInsertPoint(right);
    if (mode == 1)
      f.b.CreateStore(llvm::ConstantInt::get(f.b.getInt128Ty(), 0x10002010),
                      pointer);
    else if (mode == 2)
      f.b.CreateStore(f.b.CreateZExt(f.entry->getArg(1), f.b.getInt128Ty()),
                      pointer);
    else if (mode == 3) {
      auto unknown = f.module.getOrInsertFunction(
          "opaque",
          llvm::FunctionType::get(f.b.getVoidTy(), {f.b.getPtrTy()}, false));
      f.b.CreateCall(unknown, {cpu});
    } else
      f.b.CreateStore(llvm::ConstantInt::get(f.b.getInt128Ty(), 0x2000),
                      pointer);
    f.b.CreateBr(joined);
    f.b.SetInsertPoint(joined);
    auto *address = f.b.CreateTrunc(f.b.CreateLoad(f.b.getInt128Ty(), pointer),
                                    f.b.getInt64Ty());
    f.finish(f.access(address));
    CHECK(f.direct() == unsigned(mode == 0));
    CHECK(f.dynamic() == unsigned(mode != 0));
  }
}
TEST_CASE("Memory Pass reuses the existing MMIO interface with physical "
          "addresses and masked writes") {
  MemoryPassFixture f;
  const ReEmotionMappingRangeV1 mmio{0x4000, 0x20, 0x10002000, 3,
                                     6,      2,    UINT32_MAX};
  f.use({&mmio, 1});
  f.access(f.b.getInt64(0x4000));
  f.finish(f.access(f.b.getInt64(0x4010), 4, true));
  CHECK(f.direct() == 0);
  CHECK(f.dynamic() == 0);
  unsigned reads = 0, writes = 0;
  for (auto &i : llvm::instructions(f.entry))
    if (auto *call = llvm::dyn_cast<llvm::CallInst>(&i)) {
      const auto name = call->getCalledFunction()->getName();
      if (name == "reemotion_mmio_read_v1") {
        ++reads;
        CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(1))
                  ->equalsInt(0x10002000));
      }
      if (name == "reemotion_mmio_write_v1") {
        ++writes;
        CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(1))
                  ->equalsInt(0x10002010));
        CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(3))
                  ->equalsInt(0xffffffff));
        CHECK(llvm::cast<llvm::ConstantInt>(call->getArgOperand(4))->isZero());
      }
    }
  CHECK(reads == 1);
  CHECK(writes == 1);
}
TEST_CASE("Memory Pass rejects malformed markers and mismatched table extents "
          "stay dynamic") {
  MemoryPassFixture f;
  auto *call = f.access(f.b.getInt64(0x1000));
  call->setArgOperand(2, f.b.getInt32(1));
  f.finish(call);
  CHECK(f.dynamic() == 1);
  CHECK(f.direct() == 0);
  MemoryPassFixture bad;
  auto *broken = bad.b.CreateCall(bad.module.getOrInsertFunction(
      "opaque", llvm::FunctionType::get(bad.b.getInt32Ty(), false)));
  broken->setMetadata("reemotion.memory", llvm::MDNode::get(bad.context, {}));
  bad.b.CreateRet(broken);
  CHECK_FALSE(aot::detail::run_ee_memory_specialization_pass(bad.module));
}
