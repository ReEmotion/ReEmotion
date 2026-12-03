#include "../../src/aot/stub/ee_mmi.h"
#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include <cstring>
#include <doctest/doctest.h>
#include <set>

namespace {
using namespace reemotion;
struct MmiCase {
  const char *name;
  uint32_t word, sa;
  // A/B/LO/HI/destination, followed by result/LO/HI/SA. All are literal
  // independently authored values, rather than outputs of a tested helper.
  std::array<uint32_t, 33> words;
};
constexpr MmiCase mmi_cases[]{
#define MMI_CASE(name, encoding, sa, ...) {#name, encoding, sa, {__VA_ARGS__}},
#include "../homebrew/homebrew-ee/mmi_cases.def"
#undef MMI_CASE
};
ReEmotionB128 bits(const uint32_t *p) {
  return ReEmotionB128(p[0]) | (ReEmotionB128(p[1]) << 32) |
         (ReEmotionB128(p[2]) << 64) | (ReEmotionB128(p[3]) << 96);
}
ir::Module snippet(uint32_t word) {
  ir::SourceImage image;
  for (uint32_t j = 0; j < 4; ++j)
    image.bytes.push_back(std::byte(word >> (j * 8)));
  image.regions.push_back({0x1000, 4, 0, 4, 5, 4, 0x1000});
  const ir::CodeRange range{0x1000, 4};
  auto lifted = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(lifted);
  return std::move(*lifted);
}
ReEmotionEeContextV1 initial(const MmiCase &v) {
  ReEmotionEeContextV1 c{};
  c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  c.struct_bytes = sizeof(c);
  c.context_id = 9;
  c.lifecycle_generation = 1;
  c.state_features = 7;
  c.pc = 0x1000;
  for (uint32_t j = 1; j < 32; ++j)
    c.gpr[j] = (ReEmotionB128(0x1122334455667788ULL) << 64) | j;
  c.gpr[8] = bits(v.words.data());
  c.gpr[9] = bits(v.words.data() + 4);
  c.gpr[10] = bits(v.words.data() + 16);
  const auto lo = bits(v.words.data() + 8), hi = bits(v.words.data() + 12);
  c.lo0 = uint64_t(lo);
  c.lo1 = uint64_t(lo >> 64);
  c.hi0 = uint64_t(hi);
  c.hi1 = uint64_t(hi >> 64);
  c.sa = v.sa;
  return c;
}
void check_result(const MmiCase &v, const ReEmotionEeContextV1 &c,
                  const ReEmotionEeContextV1 &before) {
  CHECK(c.gpr[10] == bits(v.words.data() + 20));
  CHECK((ReEmotionB128(c.lo0) | (ReEmotionB128(c.lo1) << 64)) ==
        bits(v.words.data() + 24));
  CHECK((ReEmotionB128(c.hi0) | (ReEmotionB128(c.hi1) << 64)) ==
        bits(v.words.data() + 28));
  CHECK(c.sa == v.words[32]);
  for (uint32_t j = 0; j < 32; ++j)
    if (j != 10)
      CHECK(c.gpr[j] == before.gpr[j]);
  CHECK(c.pc == 0x1004);
  CHECK(c.control_flags == 0);
  CHECK(std::memcmp(c.fpr, before.fpr, sizeof(c.fpr)) == 0);
  CHECK(c.fcsr == before.fcsr);
  CHECK(c.fpu_acc == before.fpu_acc);
}
} // namespace

TEST_CASE("MMI literal vectors cover the complete legal registry and IR round "
          "trips") {
  std::set<ps2::EeOpcode> seen;
  for (const auto &v : mmi_cases) {
    INFO(std::string_view(v.name));
    const auto d = ps2::decode_ee_word(v.word, 0x1000);
    REQUIRE(d);
    const auto *info = ps2::ee_mmi_info(d->opcode);
    REQUIRE(info);
    CHECK((v.word & info->mask) == info->encoding);
    CHECK(ps2::ee_mnemonic(d->opcode) != "unknown");
    CHECK(!ps2::format_ee_instruction(*d).empty());
    seen.insert(d->opcode);
    const auto m = snippet(v.word);
    auto wire = ir::serialize_module(m);
    REQUIRE(wire);
    auto decoded = ir::parse_module(*wire);
    REQUIRE(decoded);
    CHECK(decoded->instructions[0].opcode == d->opcode);
    CHECK(decoded->instructions[0].operands == m.instructions[0].operands);
    // Every operand bit required to be zero must be checked, not ignored.
    const uint32_t zeros = info->mask & ~info->selection_mask;
    for (uint32_t j = 0; j < 32; ++j)
      if (zeros & (1u << j)) {
        const auto bad = ps2::decode_ee_word(v.word | (1u << j), 0x1000);
        REQUIRE_FALSE(bad);
        CHECK(bad.error().kind == ps2::DecodeErrorKind::reserved_encoding);
      }
  }
  CHECK(seen.size() == std::size(ps2::ee_mmi_registry));
  for (const uint32_t word : {0x70000170U, 0x70000071U}) {
    auto reserved = ps2::decode_ee_word(word, 0x1000);
    REQUIRE_FALSE(reserved);
    CHECK(reserved.error().kind == ps2::DecodeErrorKind::reserved_encoding);
  }
}

TEST_CASE("MMI literal register and accumulator results agree in IR and raw "
          "interpreters") {
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  TestMemoryView view(ram.data());
  ReEmotionMachineV1 owner{&view,   nullptr, 0,       UINT64_MAX,
                           nullptr, 0,       nullptr, 0};
  interpreter::Environment env{&view};
  env.machine = &owner;
  env.mmio.clock = test_clock_v2;
  for (const auto &v : mmi_cases) {
    INFO(std::string_view(v.name));
    auto m = snippet(v.word);
    std::memcpy(ram.data() + 0x1000, m.image.bytes.data(), 4);
    auto p = interpreter::prepare(m);
    REQUIRE(p);
    auto image = ir::describe_guest_image(m);
    REQUIRE(image);
    const auto before = initial(v);
    auto canonical = before, raw = before;
    owner.ee_cost_fp8 = 0;
    auto a = interpreter::execute(*p, canonical, env, {1});
    REQUIRE(a);
    CHECK(a->retired == 1);
    const auto canonical_cost = owner.ee_cost_fp8;
    owner.ee_cost_fp8 = 0;
    auto b = interpreter::execute_memory(*image, raw, env, {1});
    REQUIRE(b);
    CHECK(b->retired == 1);
    check_result(v, canonical, before);
    check_result(v, raw, before);
    CHECK(std::memcmp(&canonical, &raw, sizeof(raw)) == 0);
    CHECK(canonical_cost == ps2::ee_cost_fp8(m.instructions[0].opcode,
                                             m.instructions[0].cost_key));
    CHECK(owner.ee_cost_fp8 == canonical_cost);
    CHECK(std::memcmp(ram.data() + 0x1000, m.image.bytes.data(), 4) == 0);
  }
}

TEST_CASE("MMI packed overlaps r0 and absent accumulator banks preserve commit "
          "rules") {
  for (const auto &v : mmi_cases) {
    INFO(std::string_view(v.name));
    const auto decoded = ps2::decode_ee_word(v.word, 0x1000);
    REQUIRE(decoded);
    const auto *info = ps2::ee_mmi_info(decoded->opcode);
    REQUIRE(info);
    const auto &a = decoded->operands;
    const uint64_t immediate =
        info->schema == ps2::EeMmiSchema::simm ? a[1].value : a[2].value;
    auto c = initial(v);
    if (info->effects & 6) {
      c.state_features &= ~uint64_t(2);
      const auto before = c;
      CHECK(reemotion_mmi_effect(&c, uint32_t(info->opcode), a[0].index,
                                 a[1].index, a[2].index, immediate) == 3);
      CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
    }
    if ((info->effects & 1) && decoded->operands[0].width == 128) {
      auto reference = initial(v);
      c = reference;
      CHECK(reemotion_mmi_effect(&reference, uint32_t(info->opcode), 10,
                                 a[1].index, a[2].index, immediate) == 0);
      // Overlap the destination with either input while keeping that input's
      // original bits. This checks capture ordering, including variable shifts.
      for (uint32_t destination : {a[1].index, a[2].index})
        if (destination) {
          c = initial(v);
          CHECK(reemotion_mmi_effect(&c, uint32_t(info->opcode), destination,
                                     a[1].index, a[2].index, immediate) == 0);
          CHECK(c.gpr[destination] == reference.gpr[10]);
        }
      c = initial(v);
      CHECK(reemotion_mmi_effect(&c, uint32_t(info->opcode), 0, a[1].index,
                                 a[2].index, immediate) == 0);
      CHECK(c.gpr[0] == 0);
      CHECK(c.lo0 == reference.lo0);
      CHECK(c.hi0 == reference.hi0);
      CHECK(c.lo1 == reference.lo1);
      CHECK(c.hi1 == reference.hi1);
    }
  }
}

TEST_CASE("MMI native O3 preserves full state and matches independent boundary "
          "vectors") {
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  TestMemoryView view(ram.data());
  for (uint32_t index = 0; index < std::size(mmi_cases); ++index) {
    const auto &v = mmi_cases[index];
    INFO(std::string_view(v.name));
    // Direct vector lowering must match every independent opcode/edge vector,
    // including full-context and quota state, not just a sampled registry
    // subset.
    auto m = snippet(v.word);
    auto object =
        reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = aot::link_single_object(*object);
    REQUIRE(linked);
    auto package =
        runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
    REQUIRE(package);
    const auto before = initial(v);
    auto c = before;
    ReEmotionMachineV1 machine{&view,   nullptr, 0,       UINT64_MAX,
                               nullptr, 0,       nullptr, 0};
    CHECK(package->entry()(&machine, &c) == 1);
    const auto native_cost = machine.ee_cost_fp8;
    check_result(v, c, before);
    std::memcpy(ram.data() + 0x1000, m.image.bytes.data(), 4);
    auto p = interpreter::prepare(m);
    REQUIRE(p);
    auto reference = before;
    machine.ee_cost_fp8 = 0;
    interpreter::Environment environment{&view};
    environment.machine = &machine;
    environment.mmio.clock = test_clock_v2;
    auto outcome = interpreter::execute(*p, reference, environment, {1});
    REQUIRE(outcome);
    CHECK(std::memcmp(&c, &reference, sizeof(c)) == 0);
    CHECK(native_cost == machine.ee_cost_fp8);
  }
}

TEST_CASE(
    "MMI SA save restore and delayed commit survive native and raw execution") {
  // MTSAB r8,3; MFSA r11; MTSAH r8,1; BEQ r0,r0,+1;
  // MTSA r11 (slot); QFSRV r10,r8,r9. The restored byte count is four.
  constexpr uint32_t words[]{0x05180003, 0x00005828, 0x05190001,
                             0x10000001, 0x01600029, 0x710956e8};
  ir::SourceImage source;
  for (uint32_t word : words)
    for (uint32_t j = 0; j < 4; ++j)
      source.bytes.push_back(std::byte(word >> (j * 8)));
  source.regions.push_back(
      {0x1000, sizeof(words), 0, sizeof(words), 5, 4, 0x1000});
  const ir::CodeRange range{0x1000, sizeof(words)};
  auto m = ir::lift_image(std::move(source), 0x1000, {&range, 1});
  REQUIRE(m);
  auto image = ir::describe_guest_image(*m);
  REQUIRE(image);
  auto program = interpreter::prepare(*m);
  REQUIRE(program);
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  TestMemoryView view(ram.data());
  std::memcpy(ram.data() + 0x1000, m->image.bytes.data(), sizeof(words));
  auto before = initial(mmi_cases[0]);
  before.gpr[8] = 7;
  before.gpr[9] =
      ReEmotionB128(0x8877665544332211ULL) << 64 | 0xffeeddccbbaa0099ULL;
  auto raw = before;
  auto prefix = interpreter::execute_memory(*image, raw, {&view}, {4});
  REQUIRE(prefix);
  CHECK(prefix->retired == 4);
  CHECK(raw.pc == 0x1010);
  CHECK(raw.sa == 12);
  REQUIRE(raw.control_flags != 0);
  auto suffix = interpreter::execute_memory(*image, raw, {&view}, {2});
  REQUIRE(suffix);
  CHECK(suffix->retired == 2);
  CHECK(raw.pc == 0x1018);
  CHECK(raw.control_flags == 0);
  CHECK(raw.sa == 4);
  CHECK(uint64_t(raw.gpr[11]) == 4);
  const ReEmotionB128 expected =
      (ReEmotionB128(0x0000000788776655ULL) << 64) | 0x44332211ffeeddccULL;
  CHECK(raw.gpr[10] == expected);
  auto canonical = before;
  auto executed = interpreter::execute(*program, canonical, {&view}, {6});
  REQUIRE(executed);
  CHECK(std::memcmp(&raw, &canonical, sizeof(raw)) == 0);
  auto object =
      reemotion::test::compile_object(*m, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
  REQUIRE(package);
  auto native = before;
  CHECK(invoke_entry(package->entry(), &view, &native) == 1);
  CHECK(std::memcmp(&raw, &native, sizeof(raw)) == 0);
}

TEST_CASE("MMI absent accumulator bank stops before effects in native and "
          "interpreters") {
  auto m = snippet(0x71095009); // PMADDW r10,r8,r9.
  auto p = interpreter::prepare(m);
  REQUIRE(p);
  auto image = ir::describe_guest_image(m);
  REQUIRE(image);
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  TestMemoryView view(ram.data());
  std::memcpy(ram.data() + 0x1000, m.image.bytes.data(), 4);
  auto before = initial(mmi_cases[0]);
  before.state_features &= ~uint64_t(2);
  auto object = reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
  REQUIRE(object);
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
  REQUIRE(package);
  for (uint32_t engine = 0; engine < 3; ++engine) {
    auto c = before;
    if (engine == 0)
      CHECK(invoke_entry(package->entry(), &view, &c) == 3);
    else {
      auto result = engine == 1
                        ? interpreter::execute(*p, c, {&view}, {1})
                        : interpreter::execute_memory(*image, c, {&view}, {1});
      REQUIRE(result);
      CHECK(result->reason == interpreter::ExitReason::unsupported);
      CHECK(result->retired == 0);
    }
    CHECK(c.pc == before.pc);
    CHECK(c.sa == before.sa);
    CHECK(std::memcmp(c.gpr, before.gpr, sizeof(c.gpr)) == 0);
    CHECK(c.lo0 == before.lo0);
    CHECK(c.hi0 == before.hi0);
    CHECK(c.lo1 == before.lo1);
    CHECK(c.hi1 == before.hi1);
  }
}

TEST_CASE("MMI policy2 costs distinguish packed ALU multiply and divide") {
  using O = ps2::EeOpcode;
  CHECK(ps2::ee_cost_fp8(O::PADDW, 1) == 14);
  CHECK(ps2::ee_cost_fp8(O::PMADDW, 1) == 24);
  CHECK(ps2::ee_cost_fp8(O::PDIVW, 1) == 176);
  CHECK(ps2::ee_cost_fp8(O::MADDU, 1) == 16);
  CHECK(ps2::ee_cost_fp8(O::MTSAH, 1) == 9);
  // The extension must not silently change costs of existing instruction IDs.
  CHECK(ps2::ee_cost_fp8(O::MADD, 1) == 16);
  CHECK(ps2::ee_cost_fp8(O::PMFHL_LW, 1) == 9);
  CHECK(ps2::ee_cost_fp8(O::DIV1, 1) == 112);
}

TEST_CASE("MMI native overlapping packed operands use preinstruction values") {
  std::vector<uint8_t> ram(REEMOTION_STUB_RAM_BYTES);
  TestMemoryView view(ram.data());
  // PADDW r8,r8,r9 and PADDW r9,r8,r9, with four independent lane carries.
  for (uint32_t word : {0x71094008U, 0x71094808U}) {
    auto m = snippet(word);
    auto object =
        reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
    REQUIRE(object);
    auto linked = aot::link_single_object(*object);
    REQUIRE(linked);
    auto package =
        runtime::load_host_package(*linked, {nullptr, nullptr, test_clock_v2});
    REQUIRE(package);
    auto c = initial(mmi_cases[0]);
    c.gpr[8] =
        ReEmotionB128(0x00000003ffffffffULL) << 64 | 0x7fffffff00000001ULL;
    c.gpr[9] =
        ReEmotionB128(0x0000000200000001ULL) << 64 | 0x0000000100000002ULL;
    const auto before = c;
    CHECK(invoke_entry(package->entry(), &view, &c) == 1);
    const uint32_t destination = (word >> 11) & 31;
    const ReEmotionB128 expected =
        (ReEmotionB128(0x0000000500000000ULL) << 64) | 0x8000000000000003ULL;
    CHECK(c.gpr[destination] == expected);
    for (uint32_t i = 0; i < 32; ++i)
      if (i != destination)
        CHECK(c.gpr[i] == before.gpr[i]);
    CHECK(c.lo0 == before.lo0);
    CHECK(c.hi0 == before.hi0);
    CHECK(c.sa == before.sa);
  }
}
