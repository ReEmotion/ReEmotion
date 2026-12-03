#include "compiler_fixture.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <iterator>
#include <set>
#ifdef REEMOTION_TEST_NATIVE_SERIAL
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#endif

namespace {
using namespace reemotion;
std::vector<std::byte> fixture_bytes(const char *variable) {
  const auto *path = std::getenv(variable);
  REQUIRE_MESSAGE(path, variable);
  std::ifstream file(path, std::ios::binary);
  REQUIRE_MESSAGE(file.good(), path);
  const std::vector<char> raw{std::istreambuf_iterator<char>(file),
                              std::istreambuf_iterator<char>()};
  std::vector<std::byte> bytes(raw.size());
  std::memcpy(bytes.data(), raw.data(), raw.size());
  return bytes;
}
ir::Module cop1_module() {
  auto elf = aot::parse_ps2_elf(fixture_bytes("REEMOTION_TEST_COP1_ELF"));
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  return std::move(*module);
}
std::string
expected_output(const char *variable = "REEMOTION_TEST_COP1_OUTPUT") {
  const auto *path = std::getenv(variable);
  REQUIRE(path);
  std::ifstream file(path);
  REQUIRE(file.good());
  std::string output, line;
  while (std::getline(file, line))
    output += line + "\r\n";
  return output;
}
void successful(const runtime::SerialResult &result,
                const std::string &expected) {
  INFO(result.output);
  CHECK(result.output == expected);
  CHECK(result.exit_code == 0);
  CHECK(result.transmitted_bytes == expected.size());
  CHECK(result.status_reads == expected.size());
  CHECK(result.context.gpr[0] == 0);
  CHECK(result.context.gpr[2] == 0);
  CHECK(result.context.service_sequence == 1);
  CHECK(result.context.pending_operation == 0);
  CHECK(result.context.control_flags == 0);
}
} // namespace

TEST_CASE("Fresh static TLB homebrew agrees across canonical IR raw fetch and "
          "native") {
  auto elf = aot::parse_ps2_elf(fixture_bytes("REEMOTION_TEST_TLB_ELF"));
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  // All executions below own their own state and retain only the
  // module/package. Package execution has no dependency on the source ELF
  // bytes.
  elf = failure(aot::ElfError{});
  const std::string expected =
      "even actual=12345678 expected=12345678 PASS\r\n"
      "odd actual=89abcdef expected=89abcdef PASS\r\n"
      "second actual=76543210 expected=76543210 PASS\r\n"
      "scratchpad actual=10203040 expected=10203040 PASS\r\n"
      "! MMIO PASS\r\n";
  auto canonical = runtime::execute_serial_ir(*module, {100000});
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(canonical->output == expected);
  CHECK(canonical->exit_code == 0);
  CHECK(canonical->mapping_stage == 4);
  CHECK(canonical->cop0.tlb[40][2] == 0x601f);
  CHECK(canonical->cop0.tlb[43][2] == 0x004003d7);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto object = reemotion::test::compile_object(*module, {mode});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    for (auto engine : {runtime::SerialEngine::automatic,
                        runtime::SerialEngine::interpreter}) {
      runtime::SerialOptions options;
      options.engine = engine;
      auto result = runtime::execute_serial_package(*package, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->output == expected);
      CHECK(result->exit_code == 0);
      CHECK(result->mapping_stage == canonical->mapping_stage);
      CHECK(std::memcmp(&result->context, &canonical->context,
                        sizeof(result->context)) == 0);
      CHECK(std::memcmp(&result->cop0, &canonical->cop0,
                        sizeof(result->cop0)) == 0);
      CHECK(result->clock.cost_units == canonical->clock.cost_units);
    }
  }
#endif
}

TEST_CASE("Fresh COP1 homebrew reports raw results through the real serial IR "
          "execution path") {
  auto module = cop1_module();
  std::set<ps2::EeOpcode> cop1_opcodes;
  for (const auto &instruction : module.instructions)
    if (ps2::ee_is_cop1(instruction.opcode))
      cop1_opcodes.insert(instruction.opcode);
  CHECK(cop1_opcodes.size() == 34);
  const auto expected = expected_output();
  for (unsigned profile = 1; profile <= 3; ++profile) {
    CAPTURE(profile);
    module.semantic_profile_id = profile;
    auto result = runtime::execute_serial_ir(module, {1000000},
                                             interpreter::Cop1Access::enabled);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    successful(*result, expected);
    CHECK(result->used_interpreter);
    CHECK(result->interpreted_retired > 0);
  }
  CHECK_FALSE(runtime::execute_serial_ir(module, {1000000}));
  CHECK_FALSE(runtime::execute_serial_ir(module, {1000000},
                                         interpreter::Cop1Access::disabled));
}

#ifdef REEMOTION_TEST_NATIVE_SERIAL
TEST_CASE("Fresh COP1 homebrew native and IR execution agree on output and "
          "guest state") {
  const auto module = cop1_module();
  const auto expected = expected_output();
  for (unsigned profile = 1; profile <= 3; ++profile) {
    CAPTURE(profile);
    auto object = reemotion::test::compile_object(
        module,
        {aot::LlvmOptimization::o3, static_cast<ps2::Cop1Precision>(profile)});
    REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    runtime::SerialOptions options;
    options.cop1 = interpreter::Cop1Access::enabled;
    options.interpreter.instruction_limit = 1000000;
    options.engine = runtime::SerialEngine::automatic;
    auto native = runtime::execute_serial_package(*package, options);
    REQUIRE_MESSAGE(native, (native ? "" : native.error().message));
    options.engine = runtime::SerialEngine::interpreter;
    auto interpreted = runtime::execute_serial_package(*package, options);
    REQUIRE_MESSAGE(interpreted,
                    (interpreted ? "" : interpreted.error().message));
    successful(*native, expected);
    successful(*interpreted, expected);
    CHECK_FALSE(native->used_interpreter);
    CHECK(interpreted->used_interpreter);
    CHECK(native->context.pc == interpreted->context.pc);
    CHECK(native->context.fcsr == interpreted->context.fcsr);
    CHECK(native->context.fpu_acc == interpreted->context.fpu_acc);
    for (unsigned i = 0; i < 32; ++i) {
      CHECK(native->context.gpr[i] == interpreted->context.gpr[i]);
      CHECK(native->context.fpr[i] == interpreted->context.fpr[i]);
    }
  }
}
#endif

TEST_CASE(
    "COP1 homebrew prints a wrong calculated value before returning failure") {
  auto elf = aot::parse_ps2_elf(fixture_bytes("REEMOTION_TEST_COP1_ELF"));
  REQUIRE(elf);
  std::vector<std::byte> changed(elf->file_bytes().begin(),
                                 elf->file_bytes().end());
  bool patched = false;
  // Change the first 1.0 input to 2.0, leaving the independent oracle intact.
  for (const auto &range : elf->code_candidates()) {
    for (unsigned i = 0; i + 4 <= range.size; i += 4) {
      const auto offset = range.offset + i;
      if (changed[offset] == std::byte{0x80} &&
          changed[offset + 1] == std::byte{0x3f} &&
          changed[offset + 2] == std::byte{0x0c} &&
          changed[offset + 3] == std::byte{0x3c}) {
        changed[offset] = std::byte{0};
        changed[offset + 1] = std::byte{0x40};
        patched = true;
        break;
      }
    }
    if (patched)
      break;
  }
  REQUIRE(patched);
  auto modified = aot::parse_ps2_elf(std::move(changed));
  REQUIRE(modified);
  auto module = ir::lift_elf(*modified);
  REQUIRE(module);
  auto check = [](const runtime::SerialResult &result) {
    INFO(result.output);
    CHECK(result.exit_code > 0);
    CHECK(result.output.starts_with(
        "ADD.S actual=0x40800000 expected=0x40400000\r\n"));
    CHECK(result.output.ends_with("COP1 FAIL\r\n"));
  };
  auto interpreted = runtime::execute_serial_ir(
      *module, {1000000}, interpreter::Cop1Access::enabled);
  REQUIRE_MESSAGE(interpreted,
                  (interpreted ? "" : interpreted.error().message));
  check(*interpreted);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  auto object =
      reemotion::test::compile_object(*module, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  runtime::SerialOptions options;
  options.engine = runtime::SerialEngine::automatic;
  options.cop1 = interpreter::Cop1Access::enabled;
  auto native = runtime::execute_serial_package(*package, options);
  REQUIRE(native);
  check(*native);
  CHECK(native->output == interpreted->output);
#endif
}

TEST_CASE("Actual VU0 homebrew reset remains Unsupported before CPU or device "
          "effects") {
  auto elf = aot::parse_ps2_elf(fixture_bytes("REEMOTION_TEST_VU0_ELF"));
  REQUIRE(elf);
  std::uint32_t pc = 0;
  std::vector<std::byte> bytes;
  for (const auto &range : elf->code_candidates()) {
    for (unsigned i = 0; i + 4 <= range.size; i += 4) {
      auto data = elf->file_bytes().subspan(range.offset + i, 4);
      auto decoded = ps2::decode_ee_bytes(data, range.guest_address + i);
      if (decoded && decoded->opcode == ps2::EeOpcode::CTC2) {
        pc = range.guest_address + i;
        bytes.assign(data.begin(), data.end());
        break;
      }
    }
    if (!bytes.empty())
      break;
  }
  REQUIRE(bytes.size() == 4);
  ir::SourceImage image;
  image.bytes = bytes;
  image.regions.push_back({pc, 4, 0, 4, 5, 4, pc});
  const ir::CodeRange range{pc, 4};
  auto module = ir::lift_image(std::move(image), pc, {&range, 1});
  REQUIRE(module);
  auto program = interpreter::prepare(*module);
  REQUIRE(program);
  std::vector<std::uint8_t> ram(32U * 1024 * 1024);
  REQUIRE(pc <= ram.size() - 4);
  std::memcpy(ram.data() + pc, bytes.data(), 4);
  TestMemoryView view{ram.data(), nullptr, nullptr, 0, 0};
  ReEmotionEeContextV1 context{};
  context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  context.state_features = 7;
  context.pc = pc;
  context.gpr[2] = 2;
  const auto before = context;
  interpreter::Environment environment;
  environment.memory = &view;
  auto outcome = interpreter::execute(*program, context, environment);
  REQUIRE(outcome);
  CHECK(outcome->reason == interpreter::ExitReason::unsupported);
  CHECK(outcome->retired == 0);
  CHECK(std::memcmp(&context, &before, sizeof(context)) == 0);
  CHECK(std::memcmp(ram.data() + pc, bytes.data(), 4) == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  auto lowered = aot::lower_module_to_llvm(*module);
  REQUIRE(lowered);
#endif
}

TEST_CASE(
    "PS2DEV CRT0 bootstrap agrees in canonical IR raw and native execution") {
  auto elf = aot::parse_ps2_elf(fixture_bytes("REEMOTION_TEST_STARTUP_ELF"));
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  const auto expected = expected_output("REEMOTION_TEST_STARTUP_OUTPUT");
  auto canonical = runtime::execute_serial_ir(*module, {1000000});
  REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
  CHECK(canonical->output == expected);
  CHECK(canonical->exit_code == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  auto object =
      reemotion::test::compile_object(*module, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto package = aot::link_single_object(*object);
  REQUIRE(package);
  for (auto engine :
       {runtime::SerialEngine::automatic, runtime::SerialEngine::interpreter}) {
    runtime::SerialOptions options;
    options.engine = engine;
    auto result = runtime::execute_serial_package(*package, options);
    REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
    CHECK(result->output == expected);
    CHECK(result->exit_code == 0);
    CHECK(result->context.pc == canonical->context.pc);
    CHECK(result->clock.cost_units == canonical->clock.cost_units);
    CHECK(result->context.service_sequence ==
          canonical->context.service_sequence);
    for (unsigned r = 0; r < 32; ++r)
      CHECK(result->context.gpr[r] == canonical->context.gpr[r]);
    CHECK(result->used_interpreter ==
          (engine == runtime::SerialEngine::interpreter));
  }
#endif
}

TEST_CASE(
    "Real SDK kernel initialization starts and unwinds its helper thread") {
  auto elf =
      aot::parse_ps2_elf(fixture_bytes("REEMOTION_TEST_SDK_STARTUP_ELF"));
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  const auto empty_expected =
      expected_output("REEMOTION_TEST_SDK_STARTUP_OUTPUT");
  for (bool supplied : {false, true}) {
    CAPTURE(supplied);
    const std::vector<std::string> arguments =
        supplied ? std::vector<std::string>{"ReEmotion", "two words", "",
                                            "--log-level"}
                 : std::vector<std::string>{};
    auto expected = empty_expected;
    if (supplied) {
      for (const auto &[before, after] :
           {std::pair{"SDK argc actual=00000000 expected=00000000",
                      "SDK argc actual=00000004 expected=00000004"},
            std::pair{"SDK argv actual=00000000 expected=00000000",
                      "SDK argv actual=00000001 expected=00000001"}}) {
        auto at = expected.find(before);
        REQUIRE(at != std::string::npos);
        expected.replace(at, std::strlen(before), after);
      }
    }
    // Includes 672 SDK memset boundary calls plus runnable H-SYNC waits,
    // kernel Alarm callbacks and Timer2/startup; retain a finite diagnostic
    // cap.
    auto canonical = runtime::execute_serial_ir(
        *module, {8000000}, interpreter::Cop1Access::unknown,
        interpreter::Cop2Access::unknown, {}, {}, arguments);
    REQUIRE_MESSAGE(canonical, (canonical ? "" : canonical.error().message));
    if (!canonical)
      return;
    CHECK(canonical->output == expected);
    CHECK(canonical->exit_code == 0);
    CHECK(canonical->threads.starts == 4);
    CHECK(canonical->threads.waits == 9);
    CHECK(canonical->threads.interrupts >= 7);
    CHECK(canonical->threads.handlers >= 7);
    CHECK(canonical->clock.idle_cost_units > 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    // The unique runner generated this package from the fresh SDK fixture. The
    // native execution below retains no source ELF or canonical-IR dependency.
    const auto bytes = fixture_bytes("REEMOTION_TEST_SDK_STARTUP_HOST_ELF");
    for (auto engine : {runtime::SerialEngine::automatic,
                        runtime::SerialEngine::interpreter}) {
      runtime::SerialOptions options;
      options.engine = engine;
      options.arguments = arguments;
      auto result = runtime::execute_serial_package(bytes, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      if (!result)
        return;
      CHECK(result->output == expected);
      CHECK(result->exit_code == 0);
      CHECK(result->threads.starts == 4);
      CHECK(result->threads.waits == 9);
      CHECK(result->threads.interrupts == canonical->threads.interrupts);
      CHECK(result->threads.handlers == canonical->threads.handlers);
      CHECK(result->threads.switches == canonical->threads.switches);
      CHECK(result->clock.cost_units == canonical->clock.cost_units);
      CHECK(result->clock.idle_cost_units == canonical->clock.idle_cost_units);
      CHECK(result->context.pc == canonical->context.pc);
      CHECK(result->context.service_sequence ==
            canonical->context.service_sequence);
      CHECK(std::memcmp(result->context.gpr, canonical->context.gpr,
                        sizeof(result->context.gpr)) == 0);
      CHECK(result->cop0.status == canonical->cop0.status);
      CHECK(result->used_interpreter ==
            (engine == runtime::SerialEngine::interpreter));
      if (engine != runtime::SerialEngine::interpreter)
        CHECK(result->interpreted_retired == 0);
    }
#endif
  }
}
