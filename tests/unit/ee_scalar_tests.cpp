#include "../../src/aot/stub/ee_integer.h"
#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/ps2/ee_cost.hpp"
#include "reemotion/runtime/cop0_state.h"
#include <cstring>
#include <doctest/doctest.h>

namespace {
using namespace reemotion;
using O = ps2::EeOpcode;
constexpr ReEmotionB128 high = ReEmotionB128(0xaabbccdd11223344ULL) << 64;
ir::Module scalar_module(std::initializer_list<uint32_t> words) {
  ir::SourceImage image;
  for (uint32_t word : words)
    for (uint32_t j = 0; j < 4; ++j)
      image.bytes.push_back(std::byte(word >> (j * 8)));
  const auto size = uint32_t(image.bytes.size());
  image.regions.push_back({0x1000, size, 0, size, 5, 4, 0x1000});
  const ir::CodeRange range{0x1000, size};
  auto m = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(m);
  return std::move(*m);
}
ReEmotionEeContextV1 scalar_context(uint64_t a, uint64_t b) {
  ReEmotionEeContextV1 c{};
  c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  c.struct_bytes = sizeof(c);
  c.context_id = 9;
  c.lifecycle_generation = 1;
  c.state_features = 7;
  c.pc = 0x1000;
  for (uint32_t j = 1; j < 32; ++j)
    c.gpr[j] = high | j;
  c.gpr[8] = high | a;
  c.gpr[9] = high | b;
  return c;
}
struct ProbeView : TestMemoryView {
  using TestMemoryView::TestMemoryView;
  uint32_t reads{}, condition{};
};
uint32_t bc_read(ReEmotionMemoryViewV1 *base, uint64_t address, uint32_t width,
                 ReEmotionB128 *out) {
  auto &view = *static_cast<ProbeView *>(base);
  ++view.reads;
  if (width != 4)
    return 4;
  if (address == 0x1000e010)
    *out = view.condition;
  else if (address == 0x1000e020)
    *out = 1;
  else
    return 4;
  return 0;
}
struct Execution {
  std::vector<uint8_t> ram = std::vector<uint8_t>(REEMOTION_STUB_RAM_BYTES);
  ProbeView view{ram.data()};
  decltype(&bc_read) read = nullptr;
  ReEmotionMachineV1 machine{&view,   nullptr, 0,       UINT64_MAX,
                             nullptr, 0,       nullptr, 0};
  interpreter::Environment environment() {
    interpreter::Environment e{&view};
    e.machine = &machine;
    e.mmio.clock = test_clock_v2;
    e.mmio.read = read;
    return e;
  }
  void install(const ir::Module &m) {
    std::memcpy(ram.data() + 0x1000, m.image.bytes.data(),
                m.image.bytes.size());
    machine.ee_cost_fp8 = 0;
    view.reads = 0;
  }
};
struct ScalarCase {
  uint32_t word;
  O op;
  uint64_t a, b, result;
  bool fault;
};
// Expected results are literal bit patterns, independent of the C helper.
constexpr ScalarCase arithmetic[]{
    {0x01095020, O::ADD, 0x7ffffffe, 1, 0x7fffffff, false},
    {0x01095020, O::ADD, 0x7fffffff, 1, 10, true},
    {0x01095020, O::ADD, 0xffffffff, 1, 0, false},
    {0x01095022, O::SUB, 0x80000001, 1, 0xffffffff80000000ULL, false},
    {0x01095022, O::SUB, 0x80000000, 1, 10, true},
    {0x01095022, O::SUB, 0x7fffffff, 0xffffffff, 10, true},
    {0x0109502c, O::DADD, 0x7ffffffffffffffeULL, 1, 0x7fffffffffffffffULL,
     false},
    {0x0109502c, O::DADD, 0x7fffffffffffffffULL, 1, 10, true},
    {0x0109502c, O::DADD, UINT64_MAX, 1, 0, false},
    {0x610affff, O::DADDI, 0, 0, UINT64_MAX, false},
    {0x610affff, O::DADDI, 0x8000000000000000ULL, 0, 10, true},
    {0x610a7fff, O::DADDI, 0, 0, 32767, false},
    {0x610a8000, O::DADDI, 0, 0, 0xffffffffffff8000ULL, false},
    {0x0109502e, O::DSUB, 0x8000000000000001ULL, 1, 0x8000000000000000ULL,
     false},
    {0x0109502e, O::DSUB, 0x8000000000000000ULL, 1, 10, true},
    {0x0109502e, O::DSUB, 0x7fffffffffffffffULL, UINT64_MAX, 10, true},
};
struct TrapCase {
  uint32_t word;
  O op;
  uint64_t a, b;
  bool fault;
};
constexpr TrapCase traps[]{
    {0x01095570, O::TGE, UINT64_MAX, 0, false},
    {0x01095570, O::TGE, 0, 0, true},
    {0x01095571, O::TGEU, 0, UINT64_MAX, false},
    {0x01095571, O::TGEU, UINT64_MAX, 0, true},
    {0x01095572, O::TLT, 0, UINT64_MAX, false},
    {0x01095572, O::TLT, UINT64_MAX, 0, true},
    {0x01095573, O::TLTU, UINT64_MAX, 0, false},
    {0x01095573, O::TLTU, 0, UINT64_MAX, true},
    {0x01095576, O::TNE, 2, 2, false},
    {0x01095576, O::TNE, 2, 3, true},
    {0x0508ffff, O::TGEI, UINT64_MAX - 1, 0, false},
    {0x0508ffff, O::TGEI, UINT64_MAX, 0, true},
    {0x0509ffff, O::TGEIU, 0, 0, false},
    {0x0509ffff, O::TGEIU, UINT64_MAX, 0, true},
    {0x050affff, O::TLTI, 0, 0, false},
    {0x050affff, O::TLTI, UINT64_MAX - 1, 0, true},
    {0x050bffff, O::TLTIU, UINT64_MAX, 0, false},
    {0x050bffff, O::TLTIU, 0, 0, true},
    {0x050cffff, O::TEQI, 0, 0, false},
    {0x050cffff, O::TEQI, UINT64_MAX, 0, true},
    {0x050effff, O::TNEI, UINT64_MAX, 0, false},
    {0x050effff, O::TNEI, 0, 0, true},
};
// Run until the deliberately absent successor. Native cannot silently enter
// fallback; raw and canonical execution stop at the same boundary by budget,
// before attempting to fetch an absent executable byte.
void compare(Execution &e, const ir::Module &m,
             const ReEmotionEeContextV1 &before, uint32_t reason, uint64_t cost,
             uint32_t retired, interpreter::Fault fault = {}) {
  auto wire = ir::serialize_module(m);
  REQUIRE(wire);
  auto parsed = ir::parse_module(*wire);
  REQUIRE(parsed);
  REQUIRE(parsed->instructions.size() == m.instructions.size());
  for (uint32_t j = 0; j < m.instructions.size(); ++j) {
    CHECK(parsed->instructions[j].opcode == m.instructions[j].opcode);
    CHECK(parsed->instructions[j].operands == m.instructions[j].operands);
  }
  auto text = ir::format_module(*parsed);
  REQUIRE(text);
  auto p = interpreter::prepare(m);
  REQUIRE(p);
  auto image = ir::describe_guest_image(m);
  REQUIRE(image);
  auto object = reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
  INFO((object ? "" : object.error().message));
  REQUIRE(object);
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  auto package =
      runtime::load_host_package(*linked, {e.read, nullptr, test_clock_v2});
  REQUIRE(package);
  auto native = before;
  e.install(m);
  CHECK(package->entry()(&e.machine, &native) == reason);
  CHECK(e.machine.ee_cost_fp8 == cost);
  for (uint32_t engine : {0u, 1u}) {
    auto c = before;
    e.install(m);
    auto r = engine ? interpreter::execute_memory(*image, c, e.environment(),
                                                  {reason == 1 ? retired : 32})
                    : interpreter::execute(*p, c, e.environment(),
                                           {reason == 1 ? retired : 32});
    REQUIRE(r);
    CHECK(uint32_t(r->reason) == (reason == 1 && engine ? 6 : reason));
    CHECK(r->retired == retired);
    CHECK(r->fault == fault);
    CHECK(e.machine.ee_cost_fp8 == cost);
    CHECK(std::memcmp(&native, &c, sizeof(c)) == 0);
    CHECK(std::memcmp(c.fpr, before.fpr, sizeof(c.fpr)) == 0);
  }
}
} // namespace

TEST_CASE("Checked scalar arithmetic has precise native IR and raw overflow") {
  Execution e;
  for (const auto &v : arithmetic) {
    CAPTURE(v.word);
    CAPTURE(v.a);
    CAPTURE(v.b);
    auto m = scalar_module({v.word});
    CHECK(m.instructions[0].opcode == v.op);
    auto before = scalar_context(v.a, v.b);
    auto c = before;
    auto d = ps2::decode_ee_word(v.word, 0x1000);
    REQUIRE(d);
    CHECK(reemotion_integer_effect(&c, uint32_t(v.op), 10, 8, 9,
                                   d->operands[2].value) == (v.fault ? 2 : 0));
    CHECK(c.gpr[10] == (high | v.result));
    compare(e, m, before, v.fault ? 2 : 1, v.fault ? 0 : 9, v.fault ? 0 : 1,
            v.fault ? interpreter::Fault::integer_overflow
                    : interpreter::Fault::none);
    // Discarding the destination does not suppress an overflow exception.
    auto zero =
        scalar_module({v.word & ~(31u << (v.op == O::DADDI ? 16 : 11))});
    compare(e, zero, before, v.fault ? 2 : 1, v.fault ? 0 : 9, v.fault ? 0 : 1,
            v.fault ? interpreter::Fault::integer_overflow
                    : interpreter::Fault::none);
  }
}

TEST_CASE("Conditional traps compare B64 and sign extend unsigned immediates") {
  Execution e;
  for (const auto &v : traps) {
    CAPTURE(v.word);
    CAPTURE(v.a);
    CAPTURE(v.b);
    const auto m = scalar_module({v.word});
    CHECK(m.instructions[0].opcode == v.op);
    const auto before = scalar_context(v.a, v.b);
    compare(e, m, before, v.fault ? 2 : 1, v.fault ? 0 : 9, v.fault ? 0 : 1,
            v.fault ? interpreter::Fault::trap : interpreter::Fault::none);
    auto p = interpreter::prepare(m);
    REQUIRE(p);
    auto c = before;
    e.install(m);
    auto r = interpreter::execute(*p, c, e.environment(), {1});
    REQUIRE(r);
    CHECK(r->detail_code ==
          (v.fault && m.instructions[0].operand_count == 3 ? 0x155 : 0));
    CHECK(std::memcmp(c.gpr, before.gpr, sizeof(c.gpr)) == 0);
  }
}

TEST_CASE(
    "Signed likely and link branches capture before slot and link writes") {
  Execution e;
  struct Branch {
    uint32_t word;
    O op;
    bool negative, zero;
  };
  constexpr Branch branches[]{
      {0x05100002, O::BLTZAL, true, false},
      {0x05110002, O::BGEZAL, false, true},
      {0x05020002, O::BLTZL, true, false},
      {0x05030002, O::BGEZL, false, true},
      {0x05120002, O::BLTZALL, true, false},
      {0x05130002, O::BGEZALL, false, true},
      {0x59000002, O::BLEZL, true, true},
      {0x5d000002, O::BGTZL, false, false},
  };
  for (const auto &v : branches) {
    auto m = scalar_module({v.word, 0x24080007});
    for (uint64_t value : {UINT64_MAX, UINT64_C(0), UINT64_C(1)}) {
      CAPTURE(v.word);
      CAPTURE(value);
      const bool taken = value == UINT64_MAX ? v.negative
                         : value == 0        ? v.zero
                                             : !v.negative;
      const bool slot = taken || !ps2::ee_annuls_delay_slot(v.op);
      auto before = scalar_context(value, 0);
      compare(e, m, before, 1, slot ? 20 : 11, slot ? 2 : 1);
      auto p = interpreter::prepare(m);
      REQUIRE(p);
      auto c = before;
      e.install(m);
      auto r = interpreter::execute(*p, c, e.environment(), {2});
      REQUIRE(r);
      CHECK(c.pc == (taken ? 0x100c : 0x1008));
      CHECK(c.gpr[8] == (high | (slot ? 7 : value)));
      CHECK(c.gpr[31] == (high | (ps2::ee_is_link_branch(v.op) ? 0x1008 : 31)));
    }
  }
}

TEST_CASE("Annulled scalar faults cost nothing and pending slots resume once") {
  Execution e;
  auto before = scalar_context(0x7fffffff, 1);
  auto annulled =
      scalar_module({0x05020002, 0x01095020}); // BLTZL false; overflowing ADD.
  compare(e, annulled, before, 1, 11, 1);
  auto fault = scalar_module(
      {0x05110002, 0x01095020}); // BGEZAL true; ADD faults in slot.
  compare(e, fault, before, 2, 11, 1, interpreter::Fault::integer_overflow);
  auto image = ir::describe_guest_image(fault);
  REQUIRE(image);
  e.install(fault);
  auto c = before;
  auto prefix = interpreter::execute_memory(*image, c, e.environment(), {1});
  REQUIRE(prefix);
  CHECK(c.pc == 0x1004);
  CHECK(c.branch_pc == 0x1000);
  CHECK(c.gpr[31] == (high | 0x1008));
  CHECK(e.machine.ee_cost_fp8 == 11);
  auto suffix = interpreter::execute_memory(*image, c, e.environment(), {1});
  REQUIRE(suffix);
  CHECK(suffix->fault == interpreter::Fault::integer_overflow);
  CHECK(suffix->retired == 0);
  CHECK(e.machine.ee_cost_fp8 == 11);
}

TEST_CASE("COP0 likely samples changing DMAC state before its slot") {
  Execution e;
  e.read = bc_read;
  ReEmotionCop0StateV1 cop{};
  cop.layout_id = REEMOTION_COP0_LAYOUT;
  cop.status = REEMOTION_COP0_HLE_INITIAL_STATUS;
  cop.random = 47;
  e.machine.cop0 = &cop;
  for (uint32_t word : {0x41020002u, 0x41030002u}) {
    const auto m = scalar_module({word, 0x24080007});
    for (uint32_t condition : {0u, 1u, 0u}) {
      e.view.condition = condition;
      const bool taken = bool(condition) == bool(word & 0x10000);
      const auto before = scalar_context(9, 0);
      compare(e, m, before, 1, taken ? 20 : 11, taken ? 2 : 1);
      CHECK(e.view.reads == 2);
    }
  }
}

TEST_CASE(
    "Traps preserve committed prefixes and scalar overlap captures sources") {
  Execution e;
  auto before = scalar_context(3, 3);
  auto trap =
      scalar_module({0x610a0001, 0x01095570}); // DADDI succeeds, TGE traps.
  compare(e, trap, before, 2, 9, 1, interpreter::Fault::trap);
  // The same trap in a slot preserves the link and charges only the branch.
  auto slot = scalar_module({0x05110002, 0x01095570});
  compare(e, slot, before, 2, 11, 1, interpreter::Fault::trap);
  for (const auto [word, result] : {std::pair{0x01094020u, 6u},
                                    {0x01094822u, 0u},
                                    {0x0109402cu, 6u},
                                    {0x6108ffffu, 2u},
                                    {0x0109482eu, 0u}}) {
    const auto m = scalar_module({word});
    const auto d = ps2::decode_ee_word(word, 0x1000);
    REQUIRE(d);
    auto expected = before;
    expected.gpr[d->operands[0].index] = high | result;
    compare(e, m, before, 1, 9, 1);
    auto p = interpreter::prepare(m);
    REQUIRE(p);
    auto actual = before;
    e.install(m);
    auto r = interpreter::execute(*p, actual, e.environment(), {1});
    REQUIRE(r);
    CHECK(std::memcmp(actual.gpr, expected.gpr, sizeof(actual.gpr)) == 0);
  }
  // The annulled slot must not even call a device provider.
  auto annulled_mmio = scalar_module({0x05020002, 0x8d2a0000});
  before = scalar_context(1, 0x1000e010);
  e.read = bc_read;
  compare(e, annulled_mmio, before, 1, 11, 1);
  CHECK(e.view.reads == 0);
}
