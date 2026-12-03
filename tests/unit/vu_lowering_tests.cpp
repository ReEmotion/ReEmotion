#include "reemotion/aot/vu_lowering.hpp"
#include <cstdlib>
#include <doctest/doctest.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>

namespace {
reemotion::ir::Module vu_fixture() {
  const auto *path = std::getenv("REEMOTION_TEST_VU0_ELF");
  REQUIRE(path);
  auto elf = reemotion::aot::read_ps2_elf(path);
  REQUIRE(elf);
  auto module = reemotion::ir::lift_elf(*elf);
  REQUIRE(module);
  return *module;
}
} // namespace

TEST_CASE("VU backend bindings keep x86 and AArch64 FP controls separate") {
  using namespace reemotion::aot;
  const auto source = vu_fixture();
  for (auto target : {HostTarget::x86_64, HostTarget::aarch64}) {
    {
      const auto mode = LlvmOptimization::o3;
      LoweringOptions options{mode, {}, target};
      auto text = lower_vu0_kernels_to_llvm(source, options);
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext c;
      llvm::SMDiagnostic diagnostic;
      auto module = llvm::parseAssemblyString(*text, diagnostic, c);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
      const bool arm = target == HostTarget::aarch64;
      CHECK(module->getTargetTriple().isAArch64() == arm);
      CHECK((text->find("llvm.x86.") == std::string::npos) == arm);
      CHECK((text->find("llvm.aarch64.") == std::string::npos) == !arm);
      if (arm) {
        for (const auto name : {"get.fpcr", "set.fpcr", "get.fpsr", "set.fpsr"})
          CHECK(text->find(std::string("llvm.aarch64.") + name) !=
                std::string::npos);
      }
      auto object = compile_vu0_kernels_to_object(source, options);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      REQUIRE(object->size() > 64);
      CHECK((*object)[18] == std::byte(arm ? 183 : 62));
      CHECK((*object)[19] == std::byte{0});
    }
  }
}

TEST_CASE("VU0 AOT kernels verify with O3 independently of "
          "EE lowering") {
  using namespace reemotion::aot;
  const auto source = vu_fixture();
  {
    const auto optimization = LlvmOptimization::o3;
    auto text = lower_vu0_kernels_to_llvm(source, {optimization});
    REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
    llvm::LLVMContext c;
    llvm::SMDiagnostic diagnostic;
    auto module = llvm::parseAssemblyString(*text, diagnostic, c);
    REQUIRE(module);
    CHECK_FALSE(llvm::verifyModule(*module));
    auto *function = module->getFunction("reemotion_vu0_m1_b0_v7");
    REQUIRE(function);
    CHECK(function->arg_size() == 5);
    CHECK(module->getGlobalVariable("reemotion_vu0_m1_b0_v7_bytes"));
    CHECK(module->getNamedMetadata("reemotion.vu0.blocks"));
    // Explicit vector arithmetic must survive the template/optimization path;
    // scalar C interfaces remain independent of host vector calling rules.
    bool packed = false;
    for (const auto &f : *module)
      for (const auto &bb : f)
        for (const auto &instruction : bb)
          if (auto *call = llvm::dyn_cast<llvm::IntrinsicInst>(&instruction))
            if (call->getIntrinsicID() ==
                    llvm::Intrinsic::experimental_constrained_fadd &&
                call->getType() ==
                    llvm::FixedVectorType::get(llvm::Type::getFloatTy(c), 4))
              packed = true;
    CHECK(packed);
    // Entry validation lives in C; lowering passes the immutable source extent
    // and forwards rejection before translating any guest pair.
    auto object = compile_vu0_kernels_to_object(source, {optimization});
    REQUIRE(object);
    CHECK(object->size() > 64);
    CHECK((*object)[0] == std::byte{0x7f});
    CHECK((*object)[4] == std::byte{2});
    CHECK((*object)[16] ==
          std::byte{1}); // ET_REL, not a host execution package.
  }
  CHECK(lower_module_to_llvm(
      source)); // EE upload and synchronous VU imports are lowered.
  CHECK_FALSE(lower_vu0_kernels_to_llvm(
      source, {LlvmOptimization::o3, reemotion::ps2::Cop1Precision::fast}));
}

TEST_CASE("VU0 precompilation rejects unsupported supplied blocks without "
          "partial output") {
  const auto source = vu_fixture();
  auto blocks = reemotion::aot::discover_vu0_blocks(source);
  REQUIRE(blocks);
  REQUIRE_FALSE(blocks->empty());
  auto invalid = blocks->front();
  REQUIRE(invalid.bytes.size() >= 8);
  // Bypass only the hash check, so rebuilding must reject the changed encoding.
  // Other valid programs in a suite are independent compilation candidates.
  for (unsigned i = 0; i < 4; ++i)
    invalid.bytes[i] = std::byte{0xff};
  invalid.crc32c = reemotion::ps2::vu_crc32c(invalid.bytes);
  auto unsupported = reemotion::aot::lower_module_with_vu_to_llvm(
      source, std::span(&invalid, 1));
  REQUIRE_FALSE(unsupported);
  if (unsupported)
    return;
  CHECK(unsupported.error().kind ==
        reemotion::aot::LoweringErrorKind::unsupported);
  CHECK(unsupported.error().guest_pc == invalid.micro_pc);
}
