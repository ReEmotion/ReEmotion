#include "../../src/aot/stub/cop0_semantics.h"
#include "reemotion/ir/static_tlb.hpp"
#include <cstring>
#include <doctest/doctest.h>
using namespace reemotion;
namespace {
ir::Module program(std::initializer_list<uint32_t> words) {
  ir::Module m;
  m.has_entry = true;
  m.entry_pc = 0x1000;
  m.required_features = 1;
  for (const auto word : words) {
    const auto pc = 0x1000 + 4 * m.instructions.size();
    auto decoded = ps2::decode_ee_word(word, pc);
    REQUIRE(decoded);
    auto lifted = ir::lift_instruction(*decoded);
    REQUIRE(lifted);
    m.instructions.push_back(*lifted);
    for (unsigned k = 0; k < 4; ++k)
      m.image.bytes.push_back(std::byte(word >> (8 * k)));
  }
  const auto n = static_cast<uint32_t>(m.image.bytes.size());
  m.image.regions.push_back({0x1000, n, 0, n, 7, 4, 0x1000});
  m.source_spans.push_back({0x1000, n, 0, ir::source_digest(m.image.bytes)});
  m.blocks.push_back(
      {1, 0, static_cast<uint32_t>(m.instructions.size()), 0x1000, 0, 1});
  return m;
}
ir::Module initialized() {
  // Independent real encodings: indexed pair at 0x40000000, physical pages
  // 0x00180000 and 0x00181000, then an opaque syscall ends initialization.
  return program({0x24080028, 0x40880000, 0x3c084000, 0x40885000, 0x3408601f,
                  0x40881000, 0x3408605f, 0x40881800, 0x42000002, 0x0000000c});
}
} // namespace
TEST_CASE("Static mapping defaults include aliases and preserve holes") {
  auto p = runtime::default_static_mapping_plan();
  REQUIRE(runtime::validate_static_mapping(p));
  runtime::MappingBinding binding(p);
  ReEmotionMemoryViewV1 view{};
  view.mapping = &binding.state;
  uint32_t at = UINT32_MAX;
  for (auto address : {0x1000ULL, 0x20001000ULL, 0x30001000ULL, 0x80001000ULL,
                       0xa0001000ULL, 0xffffffffa0001000ULL}) {
    CHECK(reemotion_view_address(&view, address, 4, 4, &at) == 1);
    CHECK(at == 0x1000);
  }
  CHECK(reemotion_view_address(&view, 0x70000000, 16, 2, &at) == 2);
  CHECK(reemotion_view_address(&view, 0x11000000, 16, 2, &at) == 4);
  CHECK(reemotion_view_address(&view, 0x11004000, 16, 4, &at) == 5);
  CHECK(reemotion_view_address(&view, 0x1000f180, 1, 2, &at) == 3);
  CHECK(at == 0x1000f180);
  CHECK(reemotion_view_address(&view, 0x11001000, 1, 4, &at) == 0);
  CHECK(reemotion_view_address(&view, 0x11000ffc, 8, 4, &at) == 0);
  CHECK(reemotion_view_address(&view, 0x1000f180, 4, 1, &at) == 0);
  CHECK(reemotion_view_address(&view, 0x100001000ULL, 4, 4, &at) == 0);
}
TEST_CASE(
    "Static initialization requires known values and bounded control flow") {
  auto m = initialized();
  auto p = ir::analyze_static_tlb(m);
  REQUIRE(p);
  REQUIRE(p->steps.size() == 1);
  CHECK(p->steps[0].pc == 0x1020);
  CHECK(p->steps[0].index == 40);
  REQUIRE(runtime::validate_static_mapping(*p));
  uint32_t at;
  const auto &r = p->stages.back().ranges;
  CHECK(reemotion_map_address(r.data(), r.size(), 0x40000000, 4, 4, &at) == 1);
  CHECK(at == 0x180000);
  CHECK(reemotion_map_address(r.data(), r.size(), 0x40001000, 4, 2, &at) == 1);
  CHECK(at == 0x181000);
  auto unknown = program({0x40880000, 0x42000002});
  CHECK_FALSE(ir::analyze_static_tlb(unknown));
  CHECK_FALSE(ir::analyze_static_tlb(m, {2, 32, 256}));
  CHECK_FALSE(ir::analyze_static_tlb(m, {100000, 32, 0}));
  auto conflict = program({0x11000001, 0, 0x42000002});
  CHECK_FALSE(ir::analyze_static_tlb(conflict));
  // An unknown condition after the first write must not hide a back edge.
  m = initialized();
  auto branch = ps2::decode_ee_word(0x1109fffe, 0x1024);
  REQUIRE(branch);
  m.instructions.back() = *ir::lift_instruction(*branch);
  auto nop = ps2::decode_ee_word(0, 0x1028);
  m.instructions.push_back(*ir::lift_instruction(*nop));
  CHECK_FALSE(ir::analyze_static_tlb(m));
  // An opaque service followed by an ASID write in a branch slot cannot end
  // initialization at the service, even when no later TLBWI is present.
  m = initialized();
  branch = ps2::decode_ee_word(0x11090001, 0x1028);
  auto asid = ps2::decode_ee_word(0x40885000, 0x102c);
  REQUIRE(branch);
  REQUIRE(asid);
  m.instructions.push_back(*ir::lift_instruction(*branch));
  m.instructions.push_back(*ir::lift_instruction(*asid));
  CHECK_FALSE(ir::analyze_static_tlb(m));
  // Even a zero-distance logical word shift sign-extends bit31 into low64.
  // A wrong extension would take the branch and skip the required write.
  auto shifted =
      program({0x3c088000, 0x00084002, 0x3c098000, 0x1509000b, 0, 0x24080028,
               0x40880000, 0x3c084000, 0x40885000, 0x3408601f, 0x40881000,
               0x3408605f, 0x40881800, 0x42000002, 0x0000000c});
  CHECK(ir::analyze_static_tlb(shifted));
}
TEST_CASE(
    "TLB legality checks distinguish page permission and scratchpad rules") {
  const auto initial = runtime::default_static_mapping_plan().stages.front();
  ReEmotionMappingStepV1 s{0x1000, 0x01000071, 40, 0, 0x40000000, 0x601b, 0, 1};
  auto stage = runtime::apply_static_tlb(initial, s);
  REQUIRE(stage);
  uint32_t at;
  CHECK(reemotion_map_address(stage->ranges.data(), stage->ranges.size(),
                              0x40000000, 4, 4, &at) == 1);
  CHECK(reemotion_map_address(stage->ranges.data(), stage->ranges.size(),
                              0x40000000, 4, 2, &at) == 0);
  CHECK(reemotion_map_address(stage->ranges.data(), stage->ranges.size(),
                              0x40001000, 4, 4, &at) == 0);
  for (auto mask :
       {0U, 0x6000U, 0x1e000U, 0x7e000U, 0x1fe000U, 0x7fe000U, 0x1ffe000U}) {
    auto large = s;
    large.mask = mask;
    large.lo0 = large.lo1 = 0x1f;
    CHECK(runtime::apply_static_tlb(initial, large));
  }
  auto bad = s;
  bad.index = 48;
  CHECK_FALSE(runtime::apply_static_tlb(initial, bad));
  bad = s;
  bad.mask = 0x2000;
  CHECK_FALSE(runtime::apply_static_tlb(initial, bad));
  bad = s;
  bad.lo0 = 0x600b;
  CHECK_FALSE(runtime::apply_static_tlb(initial, bad));
  bad = s;
  bad.hi = 0x80000000;
  CHECK_FALSE(runtime::apply_static_tlb(initial, bad));
  s.hi = 0x50000000;
  s.lo0 = 0x8000001f;
  s.lo1 = 0x1f;
  stage = runtime::apply_static_tlb(initial, s);
  REQUIRE(stage);
  CHECK(reemotion_map_address(stage->ranges.data(), stage->ranges.size(),
                              0x50003000, 4, 2, &at) == 2);
  CHECK(at == 0x3000);
  s.lo1 ^= 4;
  CHECK_FALSE(runtime::apply_static_tlb(initial, s));
}
TEST_CASE(
    "TLB commit checks the expected PC and values without partial effects") {
  auto p = ir::analyze_static_tlb(initialized());
  REQUIRE(p);
  runtime::MappingBinding binding(*p);
  ReEmotionMemoryViewV1 view{};
  view.mapping = &binding.state;
  ReEmotionCop0StateV1 bank{};
  bank.layout_id = REEMOTION_COP0_LAYOUT;
  ReEmotionMachineV1 machine{};
  machine.memory = &view;
  machine.cop0 = &bank;
  ReEmotionEeContextV1 context{};
  const auto &s = p->steps.front();
  bank.index = s.index;
  bank.page_mask = s.mask;
  bank.entry_hi = s.hi;
  bank.entry_lo0 = s.lo0;
  bank.entry_lo1 = s.lo1;
  auto before = bank;
  CHECK(reemotion_cop0_effect(&machine, &context, s.opcode, 0, 0, s.pc + 4) ==
        3);
  CHECK(std::memcmp(&bank, &before, sizeof(bank)) == 0);
  CHECK(binding.state.stage == 0);
  bank.entry_lo0 ^= 4;
  before = bank;
  CHECK(reemotion_cop0_effect(&machine, &context, s.opcode, 0, 0, s.pc) == 3);
  CHECK(std::memcmp(&bank, &before, sizeof(bank)) == 0);
  bank.entry_lo0 ^= 4;
  CHECK(reemotion_cop0_effect(&machine, &context, s.opcode, 0, 0, s.pc) == 0);
  CHECK(binding.state.stage == 1);
  CHECK(bank.tlb[40][2] == 0x601f);
  before = bank;
  CHECK(reemotion_cop0_effect(&machine, &context, s.opcode, 0, 0, s.pc) == 3);
  CHECK(std::memcmp(&bank, &before, sizeof(bank)) == 0);
  CHECK(binding.state.stage == 1);
}
TEST_CASE(
    "Static ASID transitions retain indexed entries and AND both global bits") {
  auto p = runtime::default_static_mapping_plan();
  CHECK_FALSE(runtime::apply_static_mapping_step(
      p, {0x1000, 0x01000071, 40, 0, 0x40000001, 0x601e, 0x605e, 1}));
  CHECK_FALSE(runtime::apply_static_mapping_step(
      p, {0x1000, 0x01000043, 40, 0, 0, 0, 0, 1}));
  auto append = [&](ReEmotionMappingStepV1 s) {
    s.next_stage = p.stages.size();
    auto stage = runtime::apply_static_mapping_step(p, s);
    REQUIRE(stage);
    p.steps.push_back(s);
    p.stages.push_back(std::move(*stage));
  };
  append({0x1000, 0x01000071, 40, 0, 0x40000000, 0x601e, 0x605e, 1});
  append({0x1004, 0x01000043, 40, 0, 1, 0x601e, 0x605e, 2});
  uint32_t at;
  auto mapped = [&](uint32_t address) {
    const auto &r = p.stages.back().ranges;
    return reemotion_map_address(r.data(), r.size(), address, 4, 4, &at);
  };
  CHECK(mapped(0x40000000) == 0);
  append({0x1008, 0x01000071, 41, 0, 0x40000001, 0x609f, 0x60df, 3});
  CHECK(mapped(0x40000000) == 1);
  CHECK(at == 0x182000);
  append({0x100c, 0x01000043, 41, 0, 2, 0x609f, 0x60df, 4});
  CHECK(mapped(0x40000000) == 1);
  CHECK(at == 0x182000);
  REQUIRE(runtime::validate_static_mapping(p));
  // Switching to ASID0 makes its non-global entry and the global entry collide.
  CHECK_FALSE(runtime::apply_static_mapping_step(
      p, {0x1010, 0x01000043, 41, 0, 0, 0x609f, 0x60df, 5}));
}

TEST_CASE(
    "Static TLB proof captures signed likely conditions before checked slots") {
  // r8=-1; BLTZL takes the target captured before DADDI changes r8 to40.
  auto m = program({0x2408ffff, 0x05020001, 0x61080029, 0x40880000, 0x3c084000,
                    0x40885000, 0x3408601f, 0x40881000, 0x3408605f, 0x40881800,
                    0x42000002, 0x0000000c});
  auto p = ir::analyze_static_tlb(m);
  REQUIRE(p);
  REQUIRE(p->steps.size() == 1);
  CHECK(p->steps[0].index == 40);
  // Positive r8 makes BLTZL annul the slot, retaining index41.
  m = program({0x24080029, 0x05020001, 0x6108ffff, 0x40880000, 0x3c084000,
               0x40885000, 0x3408601f, 0x40881000, 0x3408605f, 0x40881800,
               0x42000002, 0x0000000c});
  p = ir::analyze_static_tlb(m);
  REQUIRE(p);
  CHECK(p->steps[0].index == 41);
}
