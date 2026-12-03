#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/platform/fp_environment.h"
#include "reemotion/ps2/cop1.hpp"
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <xmmintrin.h>
extern "C" uint32_t reemotion_mmio_read_v1(ReEmotionMemoryViewV1 *, uint64_t,
                                           uint32_t, ReEmotionB128 *);
extern "C" uint32_t reemotion_mmio_write_v1(ReEmotionMemoryViewV1 *, uint64_t,
                                            uint32_t, uint64_t, uint64_t);
namespace {
using namespace reemotion;
using Precision = ps2::Cop1Precision;
ir::Module fp_module(std::initializer_list<uint32_t> words) {
  ir::SourceImage image;
  for (auto word : words)
    for (unsigned byte = 0; byte < 4; ++byte)
      image.bytes.push_back(std::byte(word >> (byte * 8)));
  const uint32_t size = image.bytes.size();
  image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
  const ir::CodeRange range{0x1000, size};
  auto result = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(result);
  return std::move(*result);
}
runtime::HostPackage
fp_package(const ir::Module &module, Precision profile,
           aot::LlvmOptimization mode = aot::LlvmOptimization::o3) {
  aot::LoweringOptions options{mode, profile};
  auto object = reemotion::test::compile_object(module, options);
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto linked = aot::link_single_object(*object);
  REQUIRE_MESSAGE(linked, (linked ? "" : linked.error().message));
  auto package = runtime::load_host_package(
      *linked,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, test_clock_v2});
  REQUIRE_MESSAGE(package, (package ? "" : package.error().message));
  CHECK(package->guest_image().semantic_profile_id ==
        static_cast<unsigned>(profile));
  return std::move(*package);
}
ReEmotionEeContextV1 fp_state() {
  ReEmotionEeContextV1 state{};
  state.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  state.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  state.pc = 0x1000;
  state.state_features = 1 | REEMOTION_EE_FPR_MATERIALIZED |
                         REEMOTION_EE_COP1_ACCESS_BOUND |
                         REEMOTION_EE_COP1_ACCESS_ENABLED;
  state.gpr[0] = 99;
  state.gpr[2] = (ReEmotionB128(0x123456789abcdef0ULL) << 64) | 0x76543210;
  state.fpr[2] = 0x12345678;
  state.fpr[3] = 0x3f800000;
  state.fpr[4] = 0x40000000;
  state.fpu_acc = 0x40400000;
  state.fcsr = (1U << 23) | (1U << 17) | (1U << 16) | 0x78;
  return state;
}
void same_state(const ReEmotionEeContextV1 &native,
                const ReEmotionEeContextV1 &interpreted) {
  CHECK(native.pc == interpreted.pc);
  CHECK(native.control_flags == interpreted.control_flags);
  CHECK(native.branch_pc == interpreted.branch_pc);
  CHECK(native.after_delay_pc == interpreted.after_delay_pc);
  CHECK(native.captured_target == interpreted.captured_target);
  for (unsigned i = 0; i < 32; ++i) {
    CHECK(native.gpr[i] == interpreted.gpr[i]);
    CHECK(native.fpr[i] == interpreted.fpr[i]);
  }
  CHECK(native.fpu_acc == interpreted.fpu_acc);
  CHECK(native.fcsr == interpreted.fcsr);
  CHECK(native.state_features == interpreted.state_features);
  CHECK(native.service_sequence == interpreted.service_sequence);
}
// Literal encodings, independently fixed operand selection (fd2/fs3/ft4).
constexpr std::array numeric_words{
    0x46041880U, 0x46041881U, 0x46041882U, 0x46041883U, 0x46040084U,
    0x46001885U, 0x46001886U, 0x46001887U, 0x46041896U, 0x46041818U,
    0x46041819U, 0x4604181aU, 0x4604189cU, 0x4604189dU, 0x4604181eU,
    0x4604181fU, 0x460018a4U, 0x468018a0U, 0x460418a8U, 0x460418a9U,
    0x46041830U, 0x46041832U, 0x46041834U, 0x46041836U};
} // namespace
TEST_CASE(
    "COP1 lowering binds the selected host controls before optimization") {
  const auto mode = aot::LlvmOptimization::o3;
  for (auto target : {aot::HostTarget::x86_64, aot::HostTarget::aarch64})
    for (auto profile :
         {Precision::compatible, Precision::fast, Precision::accurate}) {
      aot::LoweringOptions options{mode, profile, target};
      const auto source = fp_module({0x46041880});
      auto text = aot::lower_module_to_llvm(source, options);
      REQUIRE_MESSAGE(text, (text ? "" : text.error().message));
      llvm::LLVMContext context;
      llvm::SMDiagnostic diagnostic;
      auto module = llvm::parseAssemblyString(*text, diagnostic, context);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
      const bool arm = target == aot::HostTarget::aarch64;
      CHECK(module->getTargetTriple().isAArch64() == arm);
      CHECK((text->find("llvm.x86.") == std::string::npos) == arm);
      CHECK((text->find("llvm.aarch64.") == std::string::npos) == !arm);
      if (arm)
        CHECK(text->find("llvm.aarch64.set.fpsr") != std::string::npos);
      auto object = reemotion::test::compile_object(source, options);
      REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
      REQUIRE(object->size() > 64);
      CHECK((*object)[18] == std::byte(arm ? 183 : 62));
    }
}

TEST_CASE(
    "Host FP profile scopes restore controls and status through nesting") {
  const auto original = reemotion_host_fp_save();
  {
    platform::FloatingEnvironment nearest;
    const auto outer = reemotion_host_fp_save();
#if defined(__x86_64__)
    CHECK((outer & 0xffc0) == 0x1f80);
#elif defined(__aarch64__)
    CHECK((outer & REEMOTION_ARM_FP_CONTROL_MASK) == 0);
    CHECK((outer >> 32) == 0);
#endif
    {
      platform::FloatingEnvironment truncating(1);
      const auto inner = reemotion_host_fp_save();
#if defined(__x86_64__)
      CHECK((inner & 0x6000) == 0x6000);
#elif defined(__aarch64__)
      CHECK((inner & 0xc00000) == 0xc00000);
#endif
    }
    CHECK(reemotion_host_fp_save() == outer);
  }
  CHECK(reemotion_host_fp_save() == original);
}

TEST_CASE("All COP1 numeric operations execute native with the packaged "
          "fallback profile") {
  for (auto profile :
       {Precision::compatible, Precision::fast, Precision::accurate})
    for (auto word : numeric_words) {
      CAPTURE(word);
      CAPTURE(static_cast<unsigned>(profile));
      auto original = fp_module({word});
      auto package = fp_package(original, profile);
      auto selected = original;
      selected.semantic_profile_id = package.guest_image().semantic_profile_id;
      ir::ProfileBindings binding{selected.id, selected.semantic_profile_id,
                                  selected.timing_profile_id,
                                  selected.image.id};
      auto program = interpreter::prepare(selected, binding);
      REQUIRE(program);
      std::vector<uint8_t> ram(32U * 1024 * 1024);
      std::memcpy(ram.data() + 0x1000, selected.image.bytes.data(),
                  selected.image.bytes.size());
      TestMemoryView memory{ram.data(), nullptr, nullptr, 0, 0};
      interpreter::Environment environment;
      environment.memory = &memory;
      for (auto input : std::array<std::array<uint32_t, 3>, 9>{
               {{0x3f800000, 0x40000000, 0x40400000},
                {0x3f800000, 0x33000000, 0x3f800000},
                {0x7f800000, 0xff800001, 0x7fc00001},
                {0x00000001, 0x80000001, 0},
                {0x7f7fffff, 0x40000000, 0x7f7fffff},
                {0x00800000, 0x3f000000, 0},
                {0, 0, 0x80000000},
                {0x40e00000, 0x40400000, 0xbf800000},
                {0xcf000000, 0xc0800000, 0x7fffffff}}}) {
        auto native = fp_state(), interpreted = native;
        native.fpr[3] = interpreted.fpr[3] = input[0];
        native.fpr[4] = interpreted.fpr[4] = input[1];
        native.fpu_acc = interpreted.fpu_acc = input[2];
        const auto saved = _mm_getcsr();
        _mm_setcsr((saved & ~0x6000U) | 0x2000U | 0x8041U);
        const auto incoming = _mm_getcsr();
        CHECK(invoke_entry(package.entry(), &memory, &native) == 1);
        CHECK(_mm_getcsr() == incoming);
        auto result = interpreter::execute(*program, interpreted, environment);
        REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
        CHECK(result->reason == interpreter::ExitReason::dispatch);
        CHECK(_mm_getcsr() == incoming);
        _mm_setcsr(saved);
        same_state(native, interpreted);
      }
    }
}
TEST_CASE("COP1 precision presets produce independent expected differences") {
  // 1 + 2^-24: RTZ1 versus nearest tie, then 1 + 3*2^-25 rounds upward only in
  // fast.
  auto module = fp_module({0x46041880});
  for (auto profile :
       {Precision::compatible, Precision::fast, Precision::accurate}) {
    auto package = fp_package(module, profile);
    auto state = fp_state();
    state.fpr[4] = 0x33c00000;
    CHECK(invoke_entry(package.entry(), nullptr, &state) == 1);
    CHECK(state.fpr[2] ==
          (profile == Precision::fast ? 0x3f800001U : 0x3f800000U));
  }
  // EE guard truncation discards this aligned operand before subtraction.
  module = fp_module({0x46041881});
  for (auto profile :
       {Precision::compatible, Precision::fast, Precision::accurate}) {
    auto package = fp_package(module, profile);
    auto state = fp_state();
    state.fpr[4] = 0x33000000;
    CHECK(invoke_entry(package.entry(), nullptr, &state) == 1);
    CHECK(state.fpr[2] ==
          (profile == Precision::compatible ? 0x3f7fffffU : 0x3f800000U));
  }
}
TEST_CASE("COP1 native helpers are selected statically with O3") {
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto source = fp_module({0x46041880});
    for (auto profile :
         {Precision::compatible, Precision::fast, Precision::accurate}) {
      auto package = fp_package(source, profile, mode);
      auto state = fp_state();
      CHECK(invoke_entry(package.entry(), nullptr, &state) == 1);
      CHECK(state.fpr[2] == 0x40400000);
      auto text = aot::lower_module_to_llvm(source, {mode, profile});
      REQUIRE(text);
      CHECK(text->find(ps2::cop1_profile_name(profile)) != std::string::npos);
      llvm::LLVMContext context;
      llvm::SMDiagnostic error;
      auto module = llvm::parseAssemblyString(*text, error, context);
      REQUIRE(module);
      CHECK_FALSE(llvm::verifyModule(*module));
    }
  }
}

namespace {
struct FpDevice {
  TestMemoryView view{};
  unsigned reads{}, writes{}, status{};
  uint64_t address{};
  unsigned width{};
  ReEmotionB128 bits{};
};
uint32_t fp_read(ReEmotionMemoryViewV1 *view, uint64_t address, uint32_t width,
                 ReEmotionB128 *out) {
  auto &device = *reinterpret_cast<FpDevice *>(view);
  ++device.reads;
  device.address = address;
  device.width = width;
  if (!device.status)
    *out = device.bits;
  return device.status;
}
uint32_t fp_write(ReEmotionMemoryViewV1 *view, uint64_t address, uint32_t width,
                  uint64_t low, uint64_t high) {
  auto &device = *reinterpret_cast<FpDevice *>(view);
  ++device.writes;
  device.address = address;
  device.width = width;
  if (!device.status)
    device.bits = (ReEmotionB128(high) << 64) | low;
  return device.status;
}
void install_fp(const ir::Module &module, std::vector<uint8_t> &ram) {
  std::memcpy(ram.data() + 0x1000, module.image.bytes.data(),
              module.image.bytes.size());
}
void install_fp(const runtime::GuestImage &image, std::vector<uint8_t> &ram) {
  for (const auto &r : image.regions)
    std::memcpy(ram.data() + r.guest_start, image.bytes.data() + r.image_offset,
                r.byte_count);
}
uint64_t fp_get(const std::vector<std::byte> &bytes, uint64_t at,
                unsigned width) {
  uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value |= uint64_t(std::to_integer<uint8_t>(bytes[at + i])) << (i * 8);
  return value;
}
void fp_set(std::vector<std::byte> &bytes, uint64_t at, uint64_t value,
            unsigned width) {
  for (unsigned i = 0; i < width; ++i)
    bytes[at + i] = std::byte(value >> (i * 8));
}
uint64_t fp_section(const std::vector<std::byte> &bytes, const char *name) {
  const auto table = fp_get(bytes, 40, 8), count = fp_get(bytes, 60, 2),
             names = table + fp_get(bytes, 62, 2) * 64;
  const auto strings = fp_get(bytes, names + 24, 8);
  for (unsigned i = 0; i < count; ++i) {
    auto at = table + i * 64;
    if (std::strcmp(reinterpret_cast<const char *>(bytes.data() + strings +
                                                   fp_get(bytes, at, 4)),
                    name) == 0)
      return at;
  }
  FAIL("Missing package section");
  return 0;
}
} // namespace
TEST_CASE(
    "COP1 native raw transfers controls and overlapping FPR destinations") {
  for (auto word :
       {0x44021800U, 0x44821800U, 0x44420000U, 0x4442f800U, 0x44c2f800U,
        0x460018c6U, 0x460418c0U, 0x46041080U, 0x46001806U}) {
    auto package = fp_package(fp_module({word}), Precision::compatible);
    auto native = fp_state(), interpreted = native;
    native.fpr[3] = interpreted.fpr[3] = 0xff800001;
    std::vector<uint8_t> ram(32U * 1024 * 1024);
    install_fp(package.guest_image(), ram);
    TestMemoryView memory{ram.data(), nullptr, nullptr, 0, 0};
    interpreter::Environment environment;
    environment.memory = &memory;

    CHECK(invoke_entry(package.entry(), &memory, &native) == 1);
    interpreter::RunOptions run;
    run.return_pc = 0x1004;
    auto result = interpreter::execute_memory(package.guest_image(),
                                              interpreted, environment, run);
    REQUIRE(result);
    same_state(native, interpreted);
    if (word == 0x44021800)
      CHECK(static_cast<uint64_t>(native.gpr[2]) == 0xffffffffff800001ULL);
    if (word == 0x44821800)
      CHECK(native.fpr[3] == 0x76543210);
    if (word == 0x44420000)
      CHECK(static_cast<uint64_t>(native.gpr[2]) == 0x2e00);
    if (word == 0x44c2f800)
      CHECK(native.fcsr == (0x76543210U & ps2::fcsr_writable));
    if (word == 0x46001806)
      CHECK(native.fpr[0] == 0xff800001); // FPR0 is writable.
  }
}
TEST_CASE(
    "COP1 branches capture C before slots and likely branches annul slots") {
  for (auto kind : {0U, 1U, 2U, 3U})
    for (bool condition : {false, true}) {
      const bool taken = (kind & 1) ? condition : !condition;
      // fallthrough writes1 and jumps out; target writes2. C.F.S is the slot.
      for (auto slot : {0x46041830U, 0x44823800U}) {
        auto module = fp_module({0x45000004U | (kind << 16), slot, 0x24020001,
                                 0x100003fc, 0, 0x24020002});
        auto package = fp_package(module, Precision::compatible);
        auto native = fp_state(), interpreted = native;
        native.fcsr = interpreted.fcsr = condition ? 1U << 23 : 0;
        native.fpr[7] = interpreted.fpr[7] = 0xdeadbeef;
        std::vector<uint8_t> ram(32U * 1024 * 1024);
        install_fp(package.guest_image(), ram);
        TestMemoryView memory{ram.data(), nullptr, nullptr, 0, 0};
        interpreter::Environment environment;
        environment.memory = &memory;

        CHECK(invoke_entry(package.entry(), &memory, &native) == 1);
        interpreter::RunOptions run;
        run.return_pc = taken ? 0x1018 : 0x2000;
        auto result = interpreter::execute_memory(
            package.guest_image(), interpreted, environment, run);
        REQUIRE(result);
        same_state(native, interpreted);
        CHECK(static_cast<uint64_t>(native.gpr[2]) == (taken ? 2 : 1));
        if (slot == 0x44823800)
          CHECK(native.fpr[7] ==
                ((kind >= 2 && !taken) ? 0xdeadbeefU : 0x76543210U));
      }
    }
}
TEST_CASE("COP1 native availability guards occur before effects including "
          "delay slots") {
  for (auto features : {1ULL, 5ULL, 5ULL | REEMOTION_EE_COP1_ACCESS_BOUND}) {
    for (auto words :
         {std::initializer_list<uint32_t>{0x46041880},
          std::initializer_list<uint32_t>{0x10000003, 0x46041880}}) {
      auto package = fp_package(fp_module(words), Precision::compatible);
      auto state = fp_state();
      state.state_features = features;
      const auto before = state.fpr[2], flags = state.fcsr;
      CHECK(invoke_entry(package.entry(), nullptr, &state) ==
            (features & REEMOTION_EE_COP1_ACCESS_BOUND ? 2 : 3));
      CHECK(state.fpr[2] == before);
      CHECK(state.fcsr == flags);
      CHECK(state.pc == (words.size() == 1 ? 0x1000 : 0x1004));
      if (words.size() == 2) {
        CHECK(state.control_flags == 3);
        CHECK(state.branch_pc == 0x1000);
        CHECK(state.captured_target == 0x1010);
      }
    }
  }
}
TEST_CASE("COP1 raw memory uses ordinary backing and context-free MMIO exactly "
          "once") {
  auto module =
      fp_module({0xe4430000, 0xc4400000}); // SWC1 f3,0(r2); LWC1 f0,0(r2)
  auto object =
      reemotion::test::compile_object(module, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {fp_read, fp_write, test_clock_v2});
  REQUIRE(package);
  for (auto address : {0x20000100U, 0x70000100U, 0xb000f130U}) {
    std::vector<uint8_t> ram(32U * 1024 * 1024);
    std::array<uint8_t, 16384> scratch{};
    FpDevice device;
    device.view.ram = ram.data();
    device.view.scratchpad = scratch.data();
    auto state = fp_state();
    state.gpr[2] = address;
    state.fpr[3] = 0xff800001;
    CHECK(invoke_entry(package->entry(), &device.view, &state) == 1);
    CHECK(state.fpr[0] == 0xff800001);
    if (address == 0xb000f130) {
      CHECK(device.reads == 1);
      CHECK(device.writes == 1);
      CHECK(device.width == 4);
      CHECK(device.address == 0x1000f130);
      CHECK(device.bits == 0xff800001);
    } else {
      CHECK(device.reads == 0);
      CHECK(device.writes == 0);
      const auto *bytes = address == 0x70000100 ? scratch.data() : ram.data();
      CHECK(bytes[0x100] == 1);
      CHECK(bytes[0x103] == 0xff);
    }
  }
  auto unaligned = fp_state();
  unaligned.gpr[2] = 0x10000001;
  CHECK(invoke_entry(package->entry(), nullptr, &unaligned) == 2);
  CHECK(unaligned.pc == 0x1000);
}
TEST_CASE("COP1 failed slot access preserves captured control for interpreter "
          "fallback") {
  auto module = fp_module({0x45010003, 0xc4430000}); // BC1T; LWC1 f3,0(r2)
  auto object =
      reemotion::test::compile_object(module, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {fp_read, fp_write, test_clock_v2});
  REQUIRE(package);
  auto state = fp_state();
  state.gpr[2] = 0x1000f130;
  std::vector<uint8_t> ram(32U * 1024 * 1024);
  install_fp(module, ram);
  FpDevice device;
  device.view.ram = ram.data();
  device.status = 3;
  CHECK(invoke_entry(package->entry(), &device.view, &state) == 3);
  CHECK(device.reads == 1);
  CHECK(state.pc == 0x1004);
  CHECK(state.fpr[3] == 0x3f800000);
  CHECK(state.control_flags == 3);
  CHECK(state.captured_target == 0x1010);
  auto program = interpreter::prepare(module);
  REQUIRE(program);
  interpreter::Environment environment;
  environment.memory = &device.view;
  environment.mmio = {fp_read, fp_write, test_clock_v2};
  device.status = 0;
  device.bits = 0xff800000;
  // Changing C cannot change a target captured by native code.
  state.fcsr = 0;
  auto result = interpreter::execute(*program, state, environment);
  REQUIRE(result);
  CHECK(device.reads == 2);
  CHECK(state.fpr[3] == 0xff800000);
  CHECK(state.pc == 0x1010);
  CHECK(state.control_flags == 0);
  result = interpreter::execute(*program, state, environment);
  REQUIRE(result);
  CHECK(device.reads == 2);
}
TEST_CASE("Numeric object and container bindings reject mismatches and unknown "
          "revisions") {
  auto module = fp_module({0x46041880});
  auto object = reemotion::test::compile_object(
      module, {aot::LlvmOptimization::o3, Precision::fast});
  REQUIRE(object);
  const auto abi = fp_section(*object, ".reemotion.abi");
  const auto abi_offset = fp_get(*object, abi + 24, 8);
  CHECK(fp_get(*object, abi + 32, 8) == 32);
  CHECK(fp_get(*object, abi_offset + 16, 4) == 2);
  for (auto value : {0U, 1U, 3U, 99U}) {
    auto bad = *object;
    fp_set(bad, abi_offset + 16, value, 4);
    CHECK_FALSE(aot::link_single_object(bad));
  }
  auto bad = *object;
  fp_set(bad, abi_offset + 20, 2, 4);
  CHECK_FALSE(aot::link_single_object(bad));
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  const auto manifest =
      fp_get(*linked, fp_section(*linked, ".reemotion.manifest") + 24, 8);
  CHECK(fp_get(*linked, manifest + 8, 4) == aot::package_protocol);
  CHECK(fp_get(*linked, manifest + 124, 4) == 1);
  CHECK(fp_get(*linked, manifest + 144, 4) == 2);
  for (auto change : std::array<std::pair<unsigned, uint32_t>, 4>{
           {{124, 0}, {124, 2}, {144, 3}, {144, 99}}}) {
    auto invalid = *linked;
    fp_set(invalid, manifest + change.first, change.second, 4);
    CHECK_FALSE(runtime::load_host_package(invalid, {}));
  }
  const auto guest_section = fp_section(*linked, ".reemotion.guest"),
             offset = fp_get(*linked, guest_section + 24, 8),
             size = fp_get(*linked, guest_section + 32, 8);
  auto extracted = runtime::parse_guest_image(
      std::span<const std::byte>(*linked).subspan(offset, size));
  REQUIRE(extracted);
  CHECK(std::equal(extracted->bytes.begin(), extracted->bytes.end(),
                   module.image.bytes.begin(), module.image.bytes.end()));
  CHECK(extracted->semantic_profile_id == 2);
  CHECK_FALSE(aot::lower_module_to_llvm(
      module, {aot::LlvmOptimization::o3, static_cast<Precision>(99)}));
}

TEST_CASE("COP1 AOT to IR to AOT keeps the selected numeric descriptor") {
  auto module =
      fp_module({0x46041880, 0x00a00008, 0, 0, 0x460410c2, 0x1000fffa, 0});
  for (auto precision :
       {Precision::compatible, Precision::fast, Precision::accurate}) {
    auto package = fp_package(module, precision);
    auto selected = module;
    selected.semantic_profile_id = package.guest_image().semantic_profile_id;
    ir::ProfileBindings bindings{selected.id, selected.semantic_profile_id,
                                 selected.timing_profile_id, selected.image.id};
    auto program = interpreter::prepare(selected, bindings);
    REQUIRE(program);
    std::vector<uint8_t> ram(32U * 1024 * 1024);
    install_fp(selected, ram);
    TestMemoryView view{ram.data(), nullptr, nullptr, 0, 0};
    interpreter::Environment environment;
    environment.memory = &view;
    auto native = fp_state(), reference = native;
    native.gpr[5] = reference.gpr[5] = 0x1010;
    CHECK(invoke_entry(package.entry(), &view, &native) == 1);
    auto first = interpreter::execute(*program, reference, environment, {3});
    REQUIRE(first);
    CHECK(first->reason == interpreter::ExitReason::instruction_limit);
    // The interpreter has already validated the completed indirect target.
    CHECK(native.control_flags == 6);
    CHECK(native.captured_target == 0x1010);
    native.control_flags = 0;
    native.captured_target = 0;
    same_state(native, reference);
    auto middle = interpreter::execute(*program, native, environment, {3});
    REQUIRE(middle);
    CHECK(middle->reason == interpreter::ExitReason::instruction_limit);
    CHECK(native.pc == 0x1000);
    auto expected_middle =
        interpreter::execute(*program, reference, environment, {3});
    REQUIRE(expected_middle);
    same_state(native, reference);
    CHECK(invoke_entry(package.entry(), &view, &native) == 1);
    auto last = interpreter::execute(*program, reference, environment, {3});
    REQUIRE(last);
    native.control_flags = 0;
    native.captured_target = 0;
    same_state(native, reference);
    CHECK(native.fpr[2] == 0x41000000); // (1+2)*2 +2 ==8.
  }
}
