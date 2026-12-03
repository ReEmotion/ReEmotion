#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/loader/host_loader.hpp"
#include <doctest/doctest.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
using namespace reemotion;
namespace {
ir::Module thread_module(std::uint32_t function = 0x1040,
                         bool indirect_selector = false, unsigned variant = 0) {
  ir::SourceImage image;
  image.bytes.resize(0x80 + 36);
  auto word = [&](unsigned offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
      image.bytes[offset + i] = std::byte(value >> (8 * i));
  };
  word(0, 0x3c040000); // lui r4,0
  word(4, 0x34843000); // ori r4,r4,0x3000
  word(8, indirect_selector ? 0x34030020 : 0x24030020);
  word(12, 0x0000000c);
  word(16, 0x24030004);
  word(20, 0x0000000c);
  if (variant == 1 || variant == 2) {
    word(12, variant == 1 ? 0x10000001 : 0x54000001);
    word(16, 0x0000000c);
    word(20, 0x24030004);
    word(24, 0x0000000c);
  } else if (variant == 3) {
    word(8, 0x24050020);
    word(12, 0x00a01825);
    word(16, 0x0000000c);
    word(20, 0x24030004);
    word(24, 0x0000000c);
  } else if (variant == 4) {
    word(8, 0x40056000);
    word(12, 0xac850004);
    word(16, 0x24030020);
    word(20, 0x0000000c);
    word(24, 0x24030004);
    word(28, 0x0000000c);
  }
  if (variant == 5) {
    word(12, 0x40056000); // mfc0 r5,Status: unknown B64
    word(16, 0x7c850000); // sq r5,0(r4): invalidates the function word
    word(20, 0x0000000c);
    word(24, 0x24030004);
    word(28, 0x0000000c);
  } else if (variant == 6) {
    word(8, 0x78850000);  // lq r5,0(r4): descriptor's low B64
    word(12, 0x24860010); // addiu r6,r4,16
    word(16, 0x7cc50000); // sq r5,0(r6)
    word(20, 0x00c02025); // or r4,r6,r0
    word(24, 0x24030020);
    word(28, 0x0000000c);
    word(32, 0x24030004);
    word(36, 0x0000000c);
  }
  word(0x40, 0x24030023);
  word(0x44, 0x0000000c);
  if (variant == 7 || variant >= 20) {
    // Known nonterminal services may precede thread registration.
    word(0x60, variant == 7    ? 0x2403006b
               : variant == 20 ? 0x24030025
               : variant == 21 ? 0x2403002d
               : variant == 22 ? 0x2403ffd2
               : variant == 23 ? 0x24030037
               : variant == 24 ? 0x2403ffc8
               : variant == 25 ? 0x24030039
               : variant == 26 ? 0x2403ffc6
                               : 0x2403ffd6);
    word(0x64, 0x0000000c);
    word(0x68, 0x08000400); // j 0x1000
  } else if (variant >= 8 && variant <= 18) {
    constexpr unsigned selectors[]{0x30, 0xffcf, 0x47, 0xffb8};
    word(0x60, 0x24030000 | selectors[(variant - 8) % 4]);
    word(0x64, 0x24040001);
    const unsigned output = variant >= 12 ? 0x3000 : variant < 10 ? 0 : 0x3024;
    word(0x68, variant == 16 ? 0x40056000 : 0x24050000 | output);
    word(0x6c, 0x0000000c);
    word(0x70, 0x08000400); // The descriptor is read only after the query.
    if (variant >= 17) {
      word(0x60, 0x24030000 | (variant == 17 ? 0x30 : 0x47));
      word(0x68, 0x3c052000); // lui r5,0x2000: a positive RAM alias
      word(0x6c, 0x34a53000); // ori r5,r5,0x3000
      word(0x70, 0x0000000c);
      word(0x74, 0x08000400);
    }
  }
  if (variant == 19) {
    word(0x40, 0x24030024); // ExitDeleteThread is terminal for this guest path.
    word(0x48, 0x24030020);
    word(0x4c,
         0x0000000c); // Must not discover an unreachable unknown descriptor.
  }
  word(0x84, function);
  word(0x88, 0x4000);
  word(0x8c, 4096);
  word(0x90, 0);
  word(0x94, 40);
  image.regions.push_back({0x1000, 0x80, 0, 0x80, 5, 4, 0x1000});
  image.regions.push_back({0x3000, 36, 0x80, 36, 3, 4, 0x3000});
  const ir::CodeRange range{0x1000, 0x80};
  auto module = ir::lift_image(
      std::move(image),
      (variant >= 7 && variant <= 18) || variant >= 20 ? 0x1060 : 0x1000,
      {&range, 1});
  REQUIRE(module);
  return std::move(*module);
}
} // namespace
TEST_CASE(
    "Materialized callback addresses remain internal indirect candidates") {
  for (unsigned variant = 0; variant < 7; ++variant) {
    ir::SourceImage image;
    image.bytes.resize(0x48);
    auto word = [&](unsigned offset, std::uint32_t value) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[offset + i] = std::byte(value >> (8 * i));
    };
    word(0, variant == 5 ? 0x3c000010 : 0x3c060010);
    word(4, 0xafa10000); // sw r1,0(r29): no GPR clobber
    word(8, 0x01003825); // or r7,r8,r0: independent unknown result
    if (variant == 6)
      word(8, 0x0008403c); // dsll32 r8,r8,0 preserves unrelated LUI
    if (variant == 2)
      word(8, 0x40066000); // mfc0 r6,Status invalidates the source
    if (variant == 3)
      word(8, 0x10000002); // branch boundary invalidates straight-line facts
    word(12, variant == 1   ? 0x34c60040 // ori
             : variant == 4 ? 0x24c60041 // unaligned candidate
             : variant == 5 ? 0x24000040 // writes to r0 are discarded
                            : 0x24c60040);
    word(16, 0xfc860000); // sd r6,0(r4): later code loads this callback
    word(20, 0x00a00008); // jr r5: target deliberately unknown here
    word(0x40, 0x03e00008);
    image.regions.push_back({0x100000, 0x48, 0, 0x48, 5, 4, 0x100000});
    const ir::CodeRange range{0x100000, 0x48};
    auto source = ir::lift_image(std::move(image), 0x100000, {&range, 1});
    REQUIRE(source);
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto text = aot::lower_module_to_llvm(*source, {mode});
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext context;
      llvm::SMDiagnostic diagnostic;
      auto module = llvm::parseAssemblyString(*text, diagnostic, context);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
      auto *targets = module->getNamedMetadata("reemotion.indirect.targets");
      REQUIRE(targets);
      bool found = false;
      for (auto *record : targets->operands())
        found |=
            llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(0))
                ->getZExtValue() == 0x100040;
      CHECK(found == (variant < 2 || variant == 3 || variant == 6));
      auto *entries = module->getNamedMetadata("reemotion.thread.entries");
      REQUIRE(entries);
      CHECK(entries->getNumOperands() == 0);
    }
  }
}

TEST_CASE("Cross-call address hints extend only guarded indirect targets") {
  for (unsigned variant = 0; variant < 5; ++variant) {
    CAPTURE(variant);
    ir::SourceImage image;
    image.bytes.resize(0x68);
    auto word = [&](unsigned offset, std::uint32_t value) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[offset + i] = std::byte(value >> (8 * i));
    };
    const unsigned base = variant == 4 ? 31 : 22;
    word(0, 0x3c000010 | (base << 16));     // lui base,0x10
    word(4, 0x0c040018);                    // jal 0x100060
    word(8, variant == 2 ? 0x26c50040 : 0); // address or NOP in the call slot
    word(12, variant == 3 ? 0x8fb60000 : 0x8fa80000);
    word(16, 0x02028021); // addu r16,r16,r2: independent unknown result
    word(20, 0x24060000); // addiu r6,r0,0
    word(24, 0x24050040 | (base << 21));
    word(28, 0x00a00008); // jr r5: must still read the actual target
    word(0x40, 0x03e00008);
    // A callee clobber may make the syntactic hint spurious. It must never
    // become a constant-register proof or a new public invocation root.
    word(0x60, variant == 1 ? 0x24160000 : 0x03e00008);
    word(0x64, variant == 1 ? 0x03e00008 : 0);
    if (variant == 1)
      image.bytes.resize(0x6c);
    const auto size = std::uint32_t(image.bytes.size());
    image.regions.push_back({0x100000, size, 0, size, 5, 4, 0x100000});
    const ir::CodeRange range{0x100000, size};
    auto source = ir::lift_image(std::move(image), 0x100000, {&range, 1});
    REQUIRE(source);
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto text = aot::lower_module_to_llvm(*source, {mode});
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext context;
      llvm::SMDiagnostic diagnostic;
      auto module = llvm::parseAssemblyString(*text, diagnostic, context);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
      bool found = false;
      for (auto *record :
           module->getNamedMetadata("reemotion.indirect.targets")->operands())
        found |=
            llvm::mdconst::extract<llvm::ConstantInt>(record->getOperand(0))
                ->getZExtValue() == 0x100040;
      CHECK(found == (variant < 3));
      CHECK(module->getNamedMetadata("reemotion.thread.entries")
                ->getNumOperands() == 0);
    }
  }
}

TEST_CASE("Interrupt and kernel Alarm registration facts provide native "
          "callback roots and quota handoffs") {
  for (auto selector : {0x10u, 0x12u, 0xfcu, 0xff03u}) {
    for (bool unknown : {false, true}) {
      ir::SourceImage image;
      image.bytes.resize(0x48);
      auto word = [&](unsigned offset, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
          image.bytes[offset + i] = std::byte(value >> (8 * i));
      };
      word(0, 0x24040002);                        // cause
      word(4, unknown ? 0x40056000 : 0x24051040); // handler, or unknown Status
      word(8, 0x2406ffff);                        // append
      word(12, 0x24030000 | selector);
      word(16, 0x0000000c);
      word(20, 0x24030004);
      word(24, 0x0000000c);
      word(0x40, 0x03e00008); // jr r31
      word(0x44, 0x2402ffff); // signed-negative result in the return slot
      image.regions.push_back({0x1000, 0x48, 0, 0x48, 5, 4, 0x1000});
      const ir::CodeRange range{0x1000, 0x48};
      auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
      REQUIRE(source);
      {
        const auto mode = aot::LlvmOptimization::o3;
        auto text = aot::lower_module_to_llvm(*source, {mode});
        if (unknown) {
          REQUIRE_FALSE(text);
          CHECK(text.error().guest_pc == 0x1010);
          CHECK(text.error().message.find("interrupt handler") !=
                std::string::npos);
          continue;
        }
        REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
        llvm::LLVMContext context;
        llvm::SMDiagnostic diagnostic;
        auto m = llvm::parseAssemblyString(*text, diagnostic, context);
        REQUIRE(m);
        CHECK_FALSE(llvm::verifyModule(*m));
        auto *entries = m->getNamedMetadata("reemotion.thread.entries");
        REQUIRE(entries);
        REQUIRE(entries->getNumOperands() == 1);
        CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                  entries->getOperand(0)->getOperand(0))
                  ->getZExtValue() == 0x1040);
        CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                  entries->getOperand(0)->getOperand(1))
                  ->getZExtValue() == 3);
        CHECK(m->getFunction("reemotion_ee_interrupt_v1") != nullptr);
        CHECK(m->getFunction("reemotion_marker_quota_v1") == nullptr);
      }
    }
  }
}

TEST_CASE(
    "Local interrupt wrapper candidates retain callback roots beyond unknown "
    "callers") {
  for (unsigned selector : {0x10u, 0x12u, 0xfcu, 0xff03u}) {
    for (unsigned variant : {0u, 1u, 2u}) {
      CAPTURE(selector);
      CAPTURE(variant);
      ir::SourceImage image;
      image.bytes.resize(0x88);
      auto word = [&](unsigned offset, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
          image.bytes[offset + i] = std::byte(value >> (8 * i));
      };
      word(0, 0x24030004); // The only initial root exits before the caller.
      word(4, 0x0000000c);
      word(0x20, 0x0c000418); // jal wrapper at0x1060
      word(0x24, variant == 1 ? 0x40056000 : 0x24051080);
      word(0x60, 0x24030000 | selector);
      word(0x64, variant == 2 ? 0x0000004c : 0x0000000c);
      word(0x68, 0x03e00008);
      word(0x80, 0x03e00008);
      image.regions.push_back({0x1000, 0x88, 0, 0x88, 5, 4, 0x1000});
      const ir::CodeRange range{0x1000, 0x88};
      auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
      REQUIRE(source);
      {
        const auto mode = aot::LlvmOptimization::o3;
        auto text = aot::lower_module_to_llvm(*source, {mode});
        REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
        llvm::LLVMContext context;
        llvm::SMDiagnostic diagnostic;
        auto m = llvm::parseAssemblyString(*text, diagnostic, context);
        REQUIRE(m);
        CHECK_FALSE(llvm::verifyModule(*m));
        auto *entries = m->getNamedMetadata("reemotion.thread.entries");
        REQUIRE(entries);
        REQUIRE(entries->getNumOperands() == (variant == 0 ? 1 : 0));
        if (!variant) {
          CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                    entries->getOperand(0)->getOperand(0))
                    ->getZExtValue() == 0x1080);
          CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                    entries->getOperand(0)->getOperand(1))
                    ->getZExtValue() == 3);
        }
      }
    }
  }
}

TEST_CASE("EE SIF services retain subsequent explicit native callback roots") {
  for (unsigned selector : {0x77u, 0xff89u, 0xff8au, 0xff88u}) {
    CAPTURE(selector);
    ir::SourceImage image;
    image.bytes.resize(0x48);
    auto word = [&](unsigned at, std::uint32_t value) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[at + i] = std::byte(value >> (8 * i));
    };
    word(0, 0x24030000 | selector);
    word(4, 0x0000000c);
    word(8, 0x24040005); // DMAC5
    word(12, 0x24051040);
    word(16, 0x24060000);
    word(20, 0x24030012);
    word(24, 0x0000000c);
    word(28, 0x24030004);
    word(32, 0x0000000c);
    word(0x40, 0x03e00008);
    image.regions.push_back({0x1000, 0x48, 0, 0x48, 5, 4, 0x1000});
    const ir::CodeRange range{0x1000, 0x48};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto text = aot::lower_module_to_llvm(*source, {mode});
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext context;
      llvm::SMDiagnostic diagnostic;
      auto m = llvm::parseAssemblyString(*text, diagnostic, context);
      REQUIRE(m);
      CHECK_FALSE(llvm::verifyModule(*m));
      auto *entries = m->getNamedMetadata("reemotion.thread.entries");
      REQUIRE(entries);
      REQUIRE(entries->getNumOperands() == 1);
      CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                entries->getOperand(0)->getOperand(0))
                ->getZExtValue() == 0x1040);
    }
  }
}

TEST_CASE("EE thread Pass discovers immutable descriptor entries from lowering "
          "facts") {
  for (unsigned variant : {0U, 7U, 8U, 9U, 10U, 11U, 19U, 20U, 21U, 22U, 23U,
                           24U, 25U, 26U, 27U}) {
    for (bool ori : {false, true}) {
      const auto source = thread_module(0x1040, ori, variant);
      {
        const auto mode = aot::LlvmOptimization::o3;
        auto text = aot::lower_module_to_llvm(source, {mode});
        REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
        CHECK(text->find("!reemotion.thread.entries") != std::string::npos);
        CHECK(text->find("!reemotion.thread.facts") == std::string::npos);
        llvm::LLVMContext c;
        llvm::SMDiagnostic diagnostic;
        auto module = llvm::parseAssemblyString(*text, diagnostic, c);
        REQUIRE(module);
        CHECK_FALSE(llvm::verifyModule(*module));
        auto *entries = module->getNamedMetadata("reemotion.thread.entries");
        REQUIRE(entries);
        REQUIRE(entries->getNumOperands() == 1);
        CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                  entries->getOperand(0)->getOperand(0))
                  ->getZExtValue() == 0x1040);
      }
    }
  }
}
TEST_CASE(
    "EE query output invalidates overlapping or unknown descriptor bytes") {
  for (unsigned variant : {12U, 13U, 14U, 15U, 16U, 17U, 18U}) {
    CAPTURE(variant);
    auto text =
        aot::lower_module_to_llvm(thread_module(0x1040, false, variant));
    REQUIRE_FALSE(text);
    CHECK(text.error().guest_pc == 0x100c);
    CHECK(text.error().message.find("CreateThread function") !=
          std::string::npos);
  }
}
TEST_CASE("SetupThread output cannot prove a stale thread descriptor") {
  for (unsigned variant = 0; variant < 4; ++variant) {
    ir::SourceImage image;
    image.bytes.resize(0x100 + 36);
    auto word = [&](unsigned offset, std::uint32_t value) {
      for (unsigned n = 0; n < 4; ++n)
        image.bytes[offset + n] = std::byte(value >> (8 * n));
    };
    word(0, 0x24040000);
    word(4, 0x24054000);
    word(8, 0x24061000);
    word(12, variant == 2 ? 0x3c072000 : 0x3c070000);
    word(16, variant == 3   ? 0x40076000
             : variant == 0 ? 0x34e73400
                            : 0x34e72fc0);
    word(20, 0x240810d0);
    word(24, 0x2403003c);
    word(28, 0x0000000c);
    word(32, 0x24043000);
    word(36, 0x24030020);
    word(40, 0x0000000c);
    word(44, 0x24030004);
    word(48, 0x0000000c);
    word(0xc0, 0x24030023);
    word(0xc4, 0x0000000c);
    word(0xd0, 0x24030023);
    word(0xd4, 0x0000000c);
    word(0x104, 0x10c0);
    word(0x108, 0x4000);
    word(0x10c, 0x1000);
    word(0x114, 40);
    image.regions.push_back({0x1000, 0x100, 0, 0x100, 5, 4, 0x1000});
    image.regions.push_back({0x3000, 36, 0x100, 36, 3, 4, 0x3000});
    const ir::CodeRange range{0x1000, 0x100};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    {
      const auto mode = aot::LlvmOptimization::o3;
      CAPTURE(variant);
      CAPTURE(mode);
      auto text = aot::lower_module_to_llvm(*source, {mode});
      if (variant) {
        // Even output payload bytes, or an alias, can overwrite the function.
        REQUIRE_FALSE(text);
        CHECK(text.error().guest_pc == 0x1028);
        CHECK(text.error().message.find("CreateThread function") !=
              std::string::npos);
      } else {
        REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
        llvm::LLVMContext context;
        llvm::SMDiagnostic diagnostic;
        auto module = llvm::parseAssemblyString(*text, diagnostic, context);
        REQUIRE(module);
        CHECK_FALSE(llvm::verifyModule(*module));
      }
    }
  }
}
TEST_CASE("EE thread discovery refuses an unproven or invalid CreateThread "
          "function") {
  for (auto function : {0U, 0x1041U, 0x3000U, 0xfffffff0U}) {
    auto result = aot::lower_module_to_llvm(thread_module(function));
    REQUIRE_FALSE(result);
    CHECK(result.error().guest_pc == 0x100c);
    CHECK(result.error().message.find("CreateThread function") !=
          std::string::npos);
  }
}

TEST_CASE(
    "Thread release termination or resume invalidates fresh descriptor bytes") {
  for (unsigned selector : {0x25u, 0x2du, 0xffd2u, 0x39u, 0xffc6u}) {
    ir::SourceImage image;
    image.bytes.resize(0x80);
    auto word = [&](unsigned offset, std::uint32_t value) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[offset + i] = std::byte(value >> (8 * i));
    };
    word(0, 0x24030022); // StartThread establishes a possible other live fiber.
    word(4, 0x0000000c);
    word(8, 0x24043000);
    word(12, 0x24051040);
    word(16,
         0xac850004); // Fresh memory becomes unknown after other guest work.
    word(20, 0x24030000 | selector);
    word(24, 0x0000000c);
    word(28, 0x24030020);
    word(32, 0x0000000c); // Its target is no longer provable after unwinding.
    word(36, 0x24030004);
    word(40, 0x0000000c);
    word(0x40, 0x24030023);
    word(0x44, 0x0000000c);
    image.regions.push_back({0x1000, 0x80, 0, 0x80, 5, 4, 0x1000});
    const ir::CodeRange range{0x1000, 0x80};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto result = aot::lower_module_to_llvm(*source, {mode});
      REQUIRE_FALSE(result);
      CHECK(result.error().guest_pc == 0x1020);
      CHECK(result.error().message.find("CreateThread function") !=
            std::string::npos);
    }
  }
}

TEST_CASE("Fresh local descriptors identify roots beyond unresolved callers") {
  for (unsigned variant = 0; variant < 12; ++variant) {
    CAPTURE(variant);
    ir::SourceImage image;
    image.bytes.resize(0x100);
    auto word = [&](unsigned offset, std::uint32_t value) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[offset + i] = std::byte(value >> (8 * i));
    };
    word(0, 0x00a00008); // An unresolved caller prevents whole-path discovery.
    word(0x20, 0x3c020000);
    word(0x24, 0x24421080);
    word(0x28, 0xafa20010); // descriptor.func at sp+16
    word(0x2c, 0x27a4000c); // descriptor at sp+12
    word(0x34, 0x0c000430); // jal CreateThread wrapper at 0x10c0
    if (variant == 1) {
      word(0x28, 0);
      word(0x38, 0xafa20010); // Construction in the call slot also counts.
    } else if (variant == 2) {
      word(0x30, 0x24030020);
      word(0x34, 0x0000000c); // Direct syscall uses the same field proof.
    } else if (variant == 3)
      word(0x24, 0x40026000); // Unknown function value.
    else if (variant == 4)
      word(0x30, 0xa3a50012); // One unknown overlapping byte invalidates it.
    else if (variant == 5)
      word(0x30, 0xacc00000); // Unknown destination could alias the record.
    else if (variant == 6) {
      word(0x30, 0x0c000438); // An unrelated call discards all local facts.
      word(0x34, 0);
      word(0x38, 0x27a4000c);
      word(0x3c, 0x0c000430);
    } else if (variant == 9)
      word(0x28, 0); // A materialized address alone is not a thread root.
    else if (variant >= 10) {
      // Symbolic stack byte offsets fffffffc..ffffffff are legal keys, not
      // DenseMap sentinels. An unknown last byte must still discard the root.
      word(0x28, 0xafa2fffc);
      word(0x2c, 0x27a4fff8);
      if (variant == 11)
        word(0x30, 0xa3a5ffff);
    }
    word(0x80, 0x24030024);
    word(0x84, 0x0000000c);
    word(0xc0, 0x24030020);
    word(0xc4, variant == 7 ? 0x0000004c : 0x0000000c);
    word(0xc8, 0x03e00008);
    word(0xcc, variant == 8 ? 0x24020001 : 0);
    word(0xe0, 0x03e00008);
    image.regions.push_back({0x1000, 0x100, 0, 0x100, 5, 4, 0x1000});
    const ir::CodeRange range{0x1000, 0x100};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto text = aot::lower_module_to_llvm(*source, {mode});
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext context;
      llvm::SMDiagnostic diagnostic;
      auto module = llvm::parseAssemblyString(*text, diagnostic, context);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
      auto *entries = module->getNamedMetadata("reemotion.thread.entries");
      REQUIRE(entries);
      CHECK(entries->getNumOperands() ==
            (variant < 3 || variant == 10 ? 1 : 0));
      if (variant < 3 || variant == 10)
        CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                  entries->getOperand(0)->getOperand(0))
                  ->getZExtValue() == 0x1080);
    }
  }
}

TEST_CASE("EE thread discovery respects syscall slots annulment and computed "
          "selectors") {
  for (unsigned variant : {1U, 2U, 3U}) {
    auto result = aot::lower_module_to_llvm(
        thread_module(variant == 2 ? 0 : 0x1040, false, variant),
        {aot::LlvmOptimization::none});
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    llvm::LLVMContext c;
    llvm::SMDiagnostic diagnostic;
    auto module = llvm::parseAssemblyString(*result, diagnostic, c);
    REQUIRE(module);
    CHECK_FALSE(llvm::verifyModule(*module));
    auto *entries = module->getNamedMetadata("reemotion.thread.entries");
    REQUIRE(entries);
    CHECK(entries->getNumOperands() == (variant == 2 ? 0 : 1));
  }
  auto unknown = aot::lower_module_to_llvm(thread_module(0x1040, false, 4));
  REQUIRE_FALSE(unknown);
  CHECK(unknown.error().guest_pc == 0x1014);
}

TEST_CASE("EE bootstrap analysis owns automatic stacks and stack-built thread "
          "descriptors") {
  ir::SourceImage image;
  image.bytes.resize(0x104);
  unsigned cursor = 0;
  auto put = [&](unsigned at, uint32_t bits) {
    for (unsigned n = 0; n < 4; ++n)
      image.bytes[at + n] = std::byte(bits >> (n * 8));
  };
  auto instruction = [&](uint32_t bits) {
    put(cursor, bits);
    cursor += 4;
  };
  instruction(0x24050000 | 0xffff); // automatic stack sentinel
  instruction(0x24061000);
  instruction(0x24073000);
  instruction(0x240810c0);
  instruction(0x2403003c);
  instruction(0x0000000c);
  instruction(0x0040e825);
  for (auto selector : {0x3dU, 0x3eU, 0x64U, 0x7fU, 0x4aU}) {
    instruction(0x24030000 | selector);
    instruction(0x0000000c);
  }
  instruction(0x27bdffc0);
  instruction(0x24021080);
  instruction(0xafa20004);
  instruction(0x03a02025);
  instruction(0x24030020);
  instruction(0x0000000c);
  instruction(0x24030004);
  instruction(0x0000000c);
  put(0x80, 0x24030023);
  put(0x84, 0x0000000c);
  put(0xc0, 0x24030023);
  put(0xc4, 0x0000000c);
  image.regions.push_back({0x1000, 0x100, 0, 0x100, 5, 4, 0x1000});
  image.regions.push_back({0x3000, 4, 0x100, 4, 3, 4, 0x3000});
  const ir::CodeRange range{0x1000, 0x100};
  auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(source);
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto text = aot::lower_module_to_llvm(*source, {mode});
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    llvm::LLVMContext c;
    llvm::SMDiagnostic diagnostic;
    auto module = llvm::parseAssemblyString(*text, diagnostic, c);
    REQUIRE(module);
    CHECK_FALSE(llvm::verifyModule(*module));
    auto *entries = module->getNamedMetadata("reemotion.thread.entries");
    REQUIRE(entries);
    REQUIRE(entries->getNumOperands() == 2);
    CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
              entries->getOperand(0)->getOperand(0))
              ->getZExtValue() == 0x1080);
    CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
              entries->getOperand(1)->getOperand(0))
              ->getZExtValue() == 0x10c0);
  }
}

TEST_CASE("Thread descriptor vector copies preserve low facts but unknown SQ "
          "invalidates them") {
  auto copied = aot::lower_module_to_llvm(thread_module(0x1040, false, 6));
  REQUIRE_MESSAGE(copied, (copied ? "" : copied.error().message));
  llvm::LLVMContext c;
  llvm::SMDiagnostic diagnostic;
  auto module = llvm::parseAssemblyString(*copied, diagnostic, c);
  REQUIRE(module);
  auto *entries = module->getNamedMetadata("reemotion.thread.entries");
  REQUIRE(entries);
  REQUIRE(entries->getNumOperands() == 1);
  CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
            entries->getOperand(0)->getOperand(0))
            ->getZExtValue() == 0x1040);
  auto unknown = aot::lower_module_to_llvm(thread_module(0x1040, false, 5));
  REQUIRE_FALSE(unknown);
  CHECK(unknown.error().guest_pc == 0x1014);
}

TEST_CASE("Bounded registration forwarders preserve only proven stack bytes") {
  for (unsigned variant = 0; variant < 5; ++variant) {
    CAPTURE(variant);
    ir::SourceImage image;
    image.bytes.resize(0x108);
    auto word = [&](unsigned at, std::uint32_t v) {
      for (unsigned i = 0; i < 4; ++i)
        image.bytes[at + i] = std::byte(v >> (8 * i));
    };
    word(0, 0x24030004);
    word(4, 0x0000000c); // Root stops before local candidates.
    word(0x20, 0x0c000410);
    word(0x24, variant == 4 ? 0x40046000 : 0x24041100);
    word(0x40, 0x27bdffe0);
    word(0x44, 0xffbf0018);
    word(0x48, 0x0c000428);
    word(0x4c, 0xafa40000); // Save callback across leaf.
    word(0x50, variant == 2 ? 0xafa20000 : 0);
    word(0x54, variant == 3 ? 0x8fa50004 : 0x8fa50000);
    word(0x58, 0x00003025);
    word(0x5c, 0x0c000430);
    word(0x60, 0x24040002);
    word(0x64, 0x03e00008);
    word(0xa0, variant == 1 ? 0xafa20000
                            : 0x40026000); // Memory leaf invalidates proof.
    word(0xa4, 0x03e00008);
    word(0xc0, 0x24030010);
    word(0xc4, 0x0000000c);
    word(0xc8, 0x03e00008);
    word(0x100, 0x03e00008);
    image.regions.push_back({0x1000, 0x108, 0, 0x108, 5, 4, 0x1000});
    const ir::CodeRange range{0x1000, 0x108};
    auto source = ir::lift_image(std::move(image), 0x1000, {&range, 1});
    REQUIRE(source);
    auto text = aot::lower_module_to_llvm(*source, {aot::LlvmOptimization::o3});
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    llvm::LLVMContext c;
    llvm::SMDiagnostic d;
    auto m = llvm::parseAssemblyString(*text, d, c);
    REQUIRE(m);
    const auto *entries = m->getNamedMetadata("reemotion.thread.entries");
    REQUIRE(entries);
    CHECK(entries->getNumOperands() == (variant == 0 ? 1 : 0));
    if (!variant)
      CHECK(llvm::mdconst::extract<llvm::ConstantInt>(
                entries->getOperand(0)->getOperand(0))
                ->getZExtValue() == 0x1100);
  }
}

TEST_CASE("Captured thread descriptors defer unknown targets to Runtime") {
  auto source = thread_module(0x1040, false, 5);
  REQUIRE_FALSE(aot::lower_module_to_llvm(source, {aot::LlvmOptimization::o3}));
  source.image.runtime_capture = true;
  auto wire = ir::serialize_module(source);
  REQUIRE(wire);
  auto restored = ir::parse_module(*wire);
  REQUIRE(restored);
  CHECK(restored->image.runtime_capture);
  auto text = aot::lower_module_to_llvm(*restored, {aot::LlvmOptimization::o3});
  REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
  llvm::LLVMContext context;
  llvm::SMDiagnostic diagnostic;
  auto module = llvm::parseAssemblyString(*text, diagnostic, context);
  REQUIRE(module);
  CHECK_FALSE(llvm::verifyModule(*module));
  const auto *entries = module->getNamedMetadata("reemotion.thread.entries");
  REQUIRE(entries);
  CHECK(entries->getNumOperands() == 0);
}
