#include "../../src/aot/stub/ee_access.h"
#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "mapping_test_view.hpp"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/ps2/cop1.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include <doctest/doctest.h>
#ifdef REEMOTION_TEST_NATIVE_IR
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#include "reemotion/loader/host_loader.hpp"
#endif

#include <array>
#include <bit>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/wait.h>
#include <tuple>
#include <unistd.h>
using namespace reemotion;
using namespace reemotion::interpreter;
using O = ps2::EeOpcode;
namespace {
std::uint32_t r(unsigned fn, unsigned rs = 1, unsigned rt = 2, unsigned rd = 3,
                unsigned shift = 0) {
  return (rs << 21) | (rt << 16) | (rd << 11) | (shift << 6) | fn;
}
std::uint32_t imm(unsigned op, unsigned rs = 1, unsigned rt = 3,
                  unsigned value = 0) {
  return (op << 26) | (rs << 21) | (rt << 16) | (value & 65535);
}
ir::Module module(std::initializer_list<std::uint32_t> words,
                  std::uint32_t base = 0x1000) {
  ir::SourceImage image;
  for (auto word : words)
    for (unsigned i = 0; i < 4; ++i)
      image.bytes.push_back(std::byte((word >> (8 * i)) & 255));
  const auto size = static_cast<std::uint32_t>(image.bytes.size());
  image.regions.push_back({base, size, 0, size, 7, 4, base});
  const ir::CodeRange range{base, size};
  auto lifted = ir::lift_image(std::move(image), base, {&range, 1});
  INFO((lifted ? "" : lifted.error().message));
  REQUIRE(lifted);
  return std::move(*lifted);
}
struct Machine {
  std::vector<std::uint8_t> ram =
      std::vector<std::uint8_t>(REEMOTION_STUB_RAM_BYTES);
  std::array<std::uint8_t, REEMOTION_STUB_SPR_BYTES> scratchpad{};
  TestMemoryView view{ram.data(), scratchpad.data(), nullptr, 0, 0};
  ReEmotionEeContextV1 context{};
  std::vector<ReEmotionProtectedRangeV0> protection;
  Machine() {
    context.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
    context.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
    context.pc = 0x1000;
    context.state_features = 7;
    context.context_id = 9;
    context.lifecycle_generation = 1;
  }
  void install(const ir::Module &m) {
    for (const auto &region : m.image.regions)
      std::memcpy(ram.data() + region.guest_start,
                  m.image.bytes.data() + region.image_offset,
                  region.byte_count);
    for (const auto &span : m.source_spans)
      protection.push_back(
          {1, span.guest_start, span.guest_start + span.byte_count});
    view.protected_ranges = protection.data();
    view.protected_count = static_cast<std::uint32_t>(protection.size());
    context.pc = m.entry_pc;
    context.control_flags = 0;
    context.branch_pc = 0;
    context.after_delay_pc = 0;
    context.captured_target = 0;
  }
  void bits(unsigned address, std::uint64_t value, unsigned width = 8) {
    for (unsigned i = 0; i < width; ++i)
      ram[address + i] = static_cast<std::uint8_t>(value >> (8 * i));
  }
  std::uint64_t read_bits(unsigned address, unsigned width = 8) const {
    std::uint64_t out = 0;
    for (unsigned i = 0; i < width; ++i)
      out |= std::uint64_t(ram[address + i]) << (8 * i);
    return out;
  }
  Environment env() {
    return {&view, {nullptr, nullptr}, nullptr, nullptr, Cop1Access::enabled};
  }
};
std::uint64_t low(B128 value) { return static_cast<std::uint64_t>(value); }
std::uint64_t sx(std::uint32_t value) {
  return static_cast<std::uint64_t>(
      static_cast<std::int64_t>(std::bit_cast<std::int32_t>(value)));
}
constexpr B128 high = B128(0x123456789abcdef0ULL) << 64;
struct Device {
  TestMemoryView view{};
  unsigned reads{}, writes{}, status{};
  std::uint64_t address{};
  unsigned width{};
  B128 value{};
  std::array<std::uint8_t, 16> log{};
};
std::uint32_t read_mmio(ReEmotionMemoryViewV1 *view, std::uint64_t address,
                        std::uint32_t width, B128 *out) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.reads;
  d.address = address;
  d.width = width;
  if (!d.status)
    *out = d.value;
  return d.status;
}
std::uint32_t write_mmio(ReEmotionMemoryViewV1 *view, std::uint64_t address,
                         std::uint32_t width, std::uint64_t lo,
                         std::uint64_t hi) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.writes;
  d.address = address;
  d.width = width;
  if (!d.status) {
    d.value = B128(lo) | (B128(hi) << 64);
    if (d.writes <= d.log.size())
      d.log[d.writes - 1] = static_cast<std::uint8_t>(lo);
  }
  return d.status;
}
struct Service {
  unsigned calls{}, action{}, progress{1}, defect{}, flags{};
  std::uint32_t code{}, pc{}, control{};
  std::uint64_t selector{}, argument{}, target{}, token{99}, sequence{};
  ReEmotionEeContextV1 *observed{};
};
std::uint32_t syscall(ReEmotionHleMachine *opaque, ReEmotionEeContextV1 *c,
                      std::uint32_t code, ReEmotionServiceReplyV1 *reply) {
  auto &s = *reinterpret_cast<Service *>(opaque);
  ++s.calls;
  s.code = code;
  s.pc = c->pc;
  s.control = c->control_flags;
  s.target = c->captured_target;
  s.observed = c;
  s.sequence = c->service_sequence;
  s.selector = static_cast<std::uint32_t>(c->gpr[3]);
  s.argument = low(c->gpr[4]);
  reply->progress = s.progress;
  reply->flags = s.flags;
  if (s.progress == 1) {
    c->gpr[2] = (c->gpr[2] & ~B128(~0ULL)) | 42;
    c->gpr[0] = 99;
  }
  if (s.progress == 2)
    reply->operation_token = s.token;
  if (s.defect == 1)
    reply->reserved = 1;
  if (s.defect == 2) {
    c->pc = 0x1008;
    c->control_flags = 0;
    c->branch_pc = 0;
    c->after_delay_pc = 0;
    c->captured_target = 0;
    ++c->control_generation;
  }
  if (s.defect == 3)
    c->context_id = 123;
  return s.action;
}
Environment env(Machine &m, Service &service) {
  auto e = m.env();
  e.syscall = syscall;
  e.hle_machine = reinterpret_cast<ReEmotionHleMachine *>(&service);
  return e;
}
Outcome run(Machine &m, const Program &p, const Environment &e,
            const RunOptions &o = {}) {
  auto out = execute(p, m.context, e, o);
  INFO((out ? "" : out.error().message));
  REQUIRE(out);
  return std::move(*out);
}
Program ready(Machine &m, ir::Module source) {
  m.install(source);
  auto p = prepare(std::move(source));
  REQUIRE(p);
  return std::move(*p);
}
} // namespace
TEST_CASE("Preparation verifies the owned module and execution rejects stale "
          "instruction bytes") {
  auto bad = module({0});
  bad.instructions[0].source_encoding = 1;
  CHECK_FALSE(prepare(std::move(bad)));
  Machine m;
  auto p = ready(m, module({imm(9, 0, 3, 7)}));
  m.ram[0x1000] ^= 1;
  const auto before = m.context;
  auto out = execute(p, m.context, m.env());
  REQUIRE_FALSE(out);
  CHECK(out.error().kind == ErrorKind::source_mismatch);
  CHECK(m.context.pc == before.pc);
  CHECK(m.context.gpr[3] == 0);
  m.context.struct_bytes = 0;
  CHECK_FALSE(execute(p, m.context, m.env()));
  m.context = before;
  m.context.control_flags = 1;
  CHECK_FALSE(execute(p, m.context, m.env()));
  auto invalid = m.env();
  invalid.memory = nullptr;
  CHECK_FALSE(execute(p, m.context, invalid));
}
TEST_CASE("Scalar arithmetic and shifts use explicit guest widths and preserve "
          "destination high half") {
  struct Vector {
    std::uint32_t word;
    std::uint64_t first, second, expected;
  };
  const Vector vectors[]{
      {imm(9, 1, 3, 0xffff), 0, 0, ~0ULL},
      {r(0x21), 0x7fffffff, 1, 0xffffffff80000000ULL},
      {r(0x23), 0, 1, ~0ULL},
      {imm(0x19, 1, 3, 0xffff), 0, 0, ~0ULL},
      {r(0x2d), ~0ULL, 1, 0},
      {r(0x2f), 0, 1, ~0ULL},
      {r(0x24), 0xaabb, 0xff00, 0xaa00},
      {imm(0xc, 1, 3, 0xff), ~0ULL, 0, 0xff},
      {r(0x25), 0xaa00, 0xbb, 0xaabb},
      {imm(0xd, 1, 3, 0xbb), 0xaa00, 0, 0xaabb},
      {r(0x26), 0xaabb, 0xff, 0xaa44},
      {imm(0xe, 1, 3, 0xff), 0xaabb, 0, 0xaa44},
      {r(0x27), 0, 0, ~0ULL},
      {imm(0xf, 0, 3, 0x8000), 0, 0, 0xffffffff80000000ULL},
      {r(0x2a), 1ULL << 63, 0, 1},
      {r(0x2b), ~0ULL, 0, 0},
      {imm(0xa, 1, 3, 0xffff), 1ULL << 63, 0, 1},
      {imm(0xb, 1, 3, 0xffff), 1, 0, 1},
      {r(0, 0, 1, 3, 31), 1, 0, 0xffffffff80000000ULL},
      {r(2, 0, 1, 3, 31), 0x80000000, 0, 1},
      {r(3, 0, 1, 3, 31), 0x80000000, 0, ~0ULL},
      {r(4, 2, 1, 3), 1, 63, 0xffffffff80000000ULL},
      {r(6, 2, 1, 3), 0x80000000, 63, 1},
      {r(7, 2, 1, 3), 0x80000000, 63, ~0ULL},
      {r(0x38, 0, 1, 3, 31), 1, 0, 1ULL << 31},
      {r(0x3c, 0, 1, 3, 31), 1, 0, 1ULL << 63},
      {r(0x3a, 0, 1, 3, 31), 1ULL << 63, 0, 1ULL << 32},
      {r(0x3e, 0, 1, 3, 31), 1ULL << 63, 0, 1},
      {r(0x3b, 0, 1, 3, 31), 1ULL << 63, 0, 0xffffffff00000000ULL},
      {r(0x3f, 0, 1, 3, 31), 1ULL << 63, 0, ~0ULL},
      {r(0x14, 2, 1, 3), 1, 127, 1ULL << 63},
      {r(0x16, 2, 1, 3), 1ULL << 63, 127, 1},
      {r(0x17, 2, 1, 3), 1ULL << 63, 127, ~0ULL},
      {r(0xb), 123, 1, 123},
      {r(0xa), 123, 0, 123},
      {r(0xb), 123, 0, 0x5555},
      {r(0xa), 123, 1, 0x5555}};
  Machine m;
  for (const auto &v : vectors) {
    m.protection.clear();
    auto p = ready(m, module({v.word}));
    m.context.gpr[1] = high | v.first;
    m.context.gpr[2] = high | v.second;
    m.context.gpr[3] = high | 0x5555;
    m.context.gpr[0] = 99;
    const auto outcome = run(m, p, m.env());
    CHECK(outcome.reason == ExitReason::dispatch);
    CHECK(outcome.retired == 1);
    CHECK(m.context.gpr[3] == (high | v.expected));
    CHECK(m.context.gpr[0] == 0);
    CHECK(m.context.pc == 0x1004);
  }
}
TEST_CASE("ADDI overflow and BREAK request precise faults without instruction "
          "retirement") {
  Machine m;
  auto p = ready(m, module({imm(8, 1, 3, 1)}));
  m.context.gpr[1] = 0x7fffffff;
  m.context.gpr[3] = high | 7;
  auto outcome = run(m, p, m.env());
  CHECK(outcome.fault == Fault::integer_overflow);
  CHECK(outcome.retired == 0);
  CHECK(m.context.gpr[3] == (high | 7));
  CHECK(m.context.pc == 0x1000);
  m.protection.clear();
  p = ready(m, module({0x0001234d}));
  outcome = run(m, p, m.env());
  CHECK(outcome.fault == Fault::breakpoint);
  CHECK(outcome.detail_code == (0x1234d >> 6));
  CHECK(outcome.retired == 0);
}
TEST_CASE("Successful ADDI and overlapping operands retain defined low-width "
          "behavior") {
  Machine m;
  auto p = ready(m, module({imm(8, 1, 1, 0xffff)}));
  m.context.gpr[1] = high | 0x80000001;
  auto out = run(m, p, m.env());
  CHECK(out.retired == 1);
  CHECK(m.context.gpr[1] == (high | 0xffffffff80000000ULL));
  m.protection.clear();
  p = ready(m, module({r(0x21, 1, 1, 1)}));
  m.context.gpr[1] = high | 0x40000000;
  run(m, p, m.env());
  CHECK(m.context.gpr[1] == (high | 0xffffffff80000000ULL));
}
TEST_CASE("Conditional links are unconditional and register jumps capture "
          "before updating links") {
  Machine m;
  for (std::uint64_t value : {0ULL, ~0ULL}) {
    m.protection.clear();
    auto p = ready(m, module({imm(1, 1, 17, 2), imm(9, 31, 2), imm(9, 0, 3, 17),
                              imm(9, 0, 4, 23)}));
    m.context.gpr[1] = value;
    m.context.gpr[31] = high;
    m.context.gpr[3] = 0;
    run(m, p, m.env());
    CHECK(m.context.gpr[31] == (high | 0x1008));
    CHECK(m.context.gpr[2] == 0x1008);
    CHECK(m.context.gpr[3] == (value ? 17 : 0));
  }
  m.protection.clear();
  auto p =
      ready(m, module({r(9, 1, 0, 31), imm(9, 31, 2), 0, imm(9, 0, 3, 42)}));
  m.context.gpr[1] = 0x100c;
  m.context.gpr[31] = high;
  run(m, p, m.env());
  CHECK(m.context.gpr[31] == (high | 0x1008));
  CHECK(m.context.gpr[2] == 0x1008);
  CHECK(m.context.gpr[3] == 42);
  m.protection.clear();
  p = ready(m, module({r(9, 1, 0, 1), 0}));
  CHECK(run(m, p, m.env()).reason == ExitReason::unsupported);
  m.protection.clear();
  p = ready(m, module({imm(1, 31, 17, 1), 0}));
  CHECK(run(m, p, m.env()).reason == ExitReason::unsupported);
}
TEST_CASE("Packed OR and unsigned saturated words update all 128 bits") {
  Machine m;
  auto p = ready(m, module({0x70221ca9}));
  m.context.gpr[1] = high | 0xaa00;
  m.context.gpr[2] = (B128(0xf0) << 120) | 0xbb;
  const auto expected = m.context.gpr[1] | m.context.gpr[2];
  run(m, p, m.env());
  CHECK(m.context.gpr[3] == expected);
  m.protection.clear();
  p = ready(m, module({0x70221c28}));
  m.context.gpr[1] =
      (B128(0xffffffff) << 96) | (B128(0xfffffffe) << 64) | (B128(5) << 32) | 1;
  m.context.gpr[2] = (B128(1) << 96) | (B128(1) << 64) | (B128(9) << 32) | 2;
  run(m, p, m.env());
  CHECK(m.context.gpr[3] == ((B128(0xffffffff) << 96) |
                             (B128(0xffffffff) << 64) | (B128(14) << 32) | 3));
}
TEST_CASE("Multiply and divide corner cases preserve the independent "
          "accumulator slot") {
  Machine m;
  for (bool pipeline1 : {false, true})
    for (bool unsign : {false, true}) {
      m.protection.clear();
      const auto word =
          (pipeline1 ? 0x70000000U : 0U) | r(unsign ? 0x19 : 0x18);
      auto p = ready(m, module({word}));
      m.context.gpr[1] = 0xffffffff;
      m.context.gpr[2] = 0xffffffff;
      m.context.gpr[3] = high;
      m.context.lo0 = 13;
      m.context.hi0 = 17;
      m.context.lo1 = 19;
      m.context.hi1 = 23;
      run(m, p, m.env());
      CHECK((pipeline1 ? m.context.lo1 : m.context.lo0) == 1);
      CHECK((pipeline1 ? m.context.hi1 : m.context.hi0) ==
            (unsign ? 0xfffffffffffffffeULL : 0));
      CHECK(m.context.gpr[3] == (high | 1));
      CHECK((pipeline1 ? m.context.lo0 : m.context.lo1) ==
            (pipeline1 ? 13 : 19));
    }
  struct Division {
    std::uint32_t dividend, divisor, q, rem;
    bool unsign;
  };
  const Division vectors[]{{7, 3, 2, 1, false},
                           {0xfffffff9, 3, 0xfffffffe, 0xffffffff, false},
                           {0x80000000, 0xffffffff, 0x80000000, 0, false},
                           {0x80000000, 0, 1, 0x80000000, false},
                           {7, 0, 0xffffffff, 7, false},
                           {0xffffffff, 0, 0xffffffff, 0xffffffff, true},
                           {0xffffffff, 2, 0x7fffffff, 1, true}};
  for (bool pipeline1 : {false, true})
    for (const auto &v : vectors) {
      m.protection.clear();
      auto p = ready(m, module({(pipeline1 ? 0x70000000U : 0U) |
                                r(v.unsign ? 0x1b : 0x1a, 1, 2, 0)}));
      m.context.gpr[1] = v.dividend;
      m.context.gpr[2] = v.divisor;
      m.context.gpr[3] = high;
      const auto out = run(m, p, m.env());
      CHECK(out.retired == 1);
      CHECK((pipeline1 ? m.context.lo1 : m.context.lo0) == sx(v.q));
      CHECK((pipeline1 ? m.context.hi1 : m.context.hi0) == sx(v.rem));
      CHECK(m.context.gpr[3] == high);
    }
  m.protection.clear();
  auto p = ready(
      m, module({r(0x11, 1, 0, 0), r(0x13, 2, 0, 0), r(0x10, 0, 0, 3),
                 r(0x12, 0, 0, 4), 0x70000000U | r(0x11, 1, 0, 0),
                 0x70000000U | r(0x13, 2, 0, 0), 0x70000000U | r(0x10, 0, 0, 5),
                 0x70000000U | r(0x12, 0, 0, 6)}));
  m.context.gpr[1] = 0x0123456789abcdefULL;
  m.context.gpr[2] = ~0ULL;
  for (unsigned i = 3; i <= 6; ++i)
    m.context.gpr[i] = high;
  run(m, p, m.env());
  CHECK(m.context.gpr[3] == (high | 0x0123456789abcdefULL));
  CHECK(m.context.gpr[4] == (high | ~0ULL));
  CHECK(m.context.gpr[5] == m.context.gpr[3]);
  CHECK(m.context.gpr[6] == m.context.gpr[4]);
  m.context.state_features = 1;
  m.context.pc = 0x1000;
  CHECK(run(m, p, m.env()).reason == ExitReason::unsupported);
}
TEST_CASE(
    "Loads and stores cover widths, signed extension, aliases and scratchpad") {
  struct Transfer {
    unsigned store, load, width;
    std::uint64_t value, expected;
  };
  const Transfer vectors[]{
      {0x28, 0x20, 1, 0x80, 0xffffffffffffff80ULL},
      {0x28, 0x24, 1, 0xff, 255},
      {0x29, 0x21, 2, 0x8001, 0xffffffffffff8001ULL},
      {0x29, 0x25, 2, 0xffff, 65535},
      {0x2b, 0x23, 4, 0x80000001, 0xffffffff80000001ULL},
      {0x2b, 0x27, 4, 0xffffffff, 0xffffffff},
      {0x3f, 0x37, 8, 0x8123456789abcdefULL, 0x8123456789abcdefULL}};
  Machine m;
  for (const auto &v : vectors)
    for (std::uint64_t base :
         {0x4000ULL, 0xffffffff80004000ULL, 0xa0004000ULL, 0x70000000ULL}) {
      m.protection.clear();
      auto p = ready(m, module({imm(v.store, 1, 2), imm(v.load, 1, 3)}));
      m.context.gpr[1] = base;
      m.context.gpr[2] = v.value;
      m.context.gpr[3] = high;
      const auto out = run(m, p, m.env());
      CHECK(out.retired == 2);
      CHECK(m.context.gpr[3] == (high | v.expected));
    }
  m.protection.clear();
  auto p = ready(m, module({imm(31, 1, 2, 15), imm(30, 1, 3, 1)}));
  m.context.gpr[1] = 0x4000;
  m.context.gpr[2] = high | 0xfedcba9876543210ULL;
  run(m, p, m.env());
  CHECK(m.context.gpr[3] == m.context.gpr[2]);
  m.protection.clear();
  p = ready(m, module({imm(0x23, 1, 3, 1)}));
  m.context.gpr[1] = 0x4000;
  m.context.gpr[3] = high;
  auto fault = run(m, p, m.env());
  CHECK(fault.fault == Fault::address_load);
  CHECK(fault.retired == 0);
  CHECK(m.context.gpr[3] == high);
  m.context.gpr[1] = 0x02000000 - 1;
  fault = run(m, p, m.env());
  CHECK(fault.reason == ExitReason::guest_fault);
}
TEST_CASE(
    "Unaligned merge loads use independent byte vectors for every offset") {
  const std::uint64_t lwl[]{0x11bbccdd, 0x2211ccdd, 0x332211dd, 0x44332211};
  const std::uint64_t lwr[]{0x44332211, 0xaa443322, 0xaabb4433, 0xaabbcc44};
  const std::uint64_t ldl[]{0x11eeddccbbaa9988ULL, 0x2211ddccbbaa9988ULL,
                            0x332211ccbbaa9988ULL, 0x44332211bbaa9988ULL,
                            0x5544332211aa9988ULL, 0x6655443322119988ULL,
                            0x7766554433221188ULL, 0x8877665544332211ULL};
  const std::uint64_t ldr[]{0x8877665544332211ULL, 0xff88776655443322ULL,
                            0xffee887766554433ULL, 0xffeedd8877665544ULL,
                            0xffeeddcc88776655ULL, 0xffeeddccbb887766ULL,
                            0xffeeddccbbaa8877ULL, 0xffeeddccbbaa9988ULL};
  Machine m;
  m.bits(0x4000, 0x8877665544332211ULL);
  for (unsigned op : {0x22U, 0x26U, 0x1aU, 0x1bU}) {
    const unsigned n = op < 0x20 ? 8 : 4;
    for (unsigned offset = 0; offset < n; ++offset) {
      m.protection.clear();
      auto p = ready(m, module({imm(op, 1, 3, offset)}));
      m.context.gpr[1] = 0x4000;
      m.context.gpr[3] =
          high | (n == 4 ? 0xaabbccddULL : 0xffeeddccbbaa9988ULL);
      run(m, p, m.env());
      auto expected = op == 0x22   ? lwl[offset]
                      : op == 0x26 ? lwr[offset]
                      : op == 0x1a ? ldl[offset]
                                   : ldr[offset];
      if (n == 4)
        expected = sx(static_cast<std::uint32_t>(expected));
      CHECK(m.context.gpr[3] == (high | expected));
    }
  }
}
TEST_CASE("Unaligned merge stores apply selected bytes without memory "
          "read-modify-write") {
  const std::uint64_t swl[]{0xa5a5a544, 0xa5a54433, 0xa5443322, 0x44332211};
  const std::uint64_t swr[]{0x44332211, 0x332211a5, 0x2211a5a5, 0x11a5a5a5};
  const std::uint64_t sdl[]{0xa5a5a5a5a5a5a588ULL, 0xa5a5a5a5a5a58877ULL,
                            0xa5a5a5a5a5887766ULL, 0xa5a5a5a588776655ULL,
                            0xa5a5a58877665544ULL, 0xa5a5887766554433ULL,
                            0xa588776655443322ULL, 0x8877665544332211ULL};
  const std::uint64_t sdr[]{0x8877665544332211ULL, 0x77665544332211a5ULL,
                            0x665544332211a5a5ULL, 0x5544332211a5a5a5ULL,
                            0x44332211a5a5a5a5ULL, 0x332211a5a5a5a5a5ULL,
                            0x2211a5a5a5a5a5a5ULL, 0x11a5a5a5a5a5a5a5ULL};
  Machine m;
  for (unsigned op : {0x2aU, 0x2eU, 0x2cU, 0x2dU}) {
    const unsigned n = (op == 0x2a || op == 0x2e) ? 4 : 8;
    for (unsigned offset = 0; offset < n; ++offset) {
      m.bits(0x4000, 0xa5a5a5a5a5a5a5a5ULL);
      m.protection.clear();
      auto p = ready(m, module({imm(op, 1, 2, offset)}));
      m.context.gpr[1] = 0x4000;
      m.context.gpr[2] = 0x8877665544332211ULL;
      run(m, p, m.env());
      CHECK(m.read_bits(0x4000, n) == (op == 0x2a   ? swl[offset]
                                       : op == 0x2e ? swr[offset]
                                       : op == 0x2c ? sdl[offset]
                                                    : sdr[offset]));
    }
  }
}
TEST_CASE("Raw COP1 transfers retain exponent255 bits and require materialized "
          "FPR state") {
  Machine m;
  auto p = ready(
      m, module({0x44820800, 0x44030800, imm(0x39, 1, 1), imm(0x31, 1, 2)}));
  m.context.gpr[1] = 0x4000;
  m.context.gpr[2] = 0xff800000;
  m.context.gpr[3] = high;
  auto out = run(m, p, m.env());
  CHECK(out.retired == 4);
  CHECK(m.context.fpr[1] == 0xff800000);
  CHECK(m.context.fpr[2] == 0xff800000);
  CHECK(m.context.gpr[3] == (high | 0xffffffffff800000ULL));
  m.context.pc = 0x1000;
  m.context.state_features = 3;
  CHECK(run(m, p, m.env()).reason == ExitReason::unsupported);
  m.context.state_features = 7;
  auto unbound = m.env();
  unbound.cop1 = Cop1Access::unknown;
  CHECK(run(m, p, unbound).reason == ExitReason::unsupported);
  unbound.cop1 = Cop1Access::disabled;
  auto fault = run(m, p, unbound);
  CHECK(fault.fault == Fault::coprocessor_unusable);
  CHECK(fault.detail_code == 1);
  CHECK(fault.retired == 0);
}
TEST_CASE("Branches capture conditions and targets before slots, with likely "
          "annulment") {
  Machine m;
  for (unsigned op : {4U, 5U, 0x14U, 0x15U})
    for (bool equal : {false, true}) {
      m.protection.clear();
      auto p = ready(m, module({imm(op, 1, 2, 2), imm(9, 0, 1, 99),
                                imm(9, 0, 3, 7), imm(9, 0, 4, 11)}));
      m.context.gpr[1] = 1;
      m.context.gpr[2] = equal ? 1 : 2;
      m.context.gpr[3] = 0;
      m.context.gpr[4] = 0;
      auto out = run(m, p, m.env());
      const bool taken = (op == 4 || op == 0x14) == equal;
      CHECK(m.context.gpr[3] == (taken ? 0 : 7));
      CHECK(m.context.gpr[4] == 11);
      CHECK(m.context.gpr[1] == ((op >= 0x14 && !taken) ? 1 : 99));
      CHECK(out.retired == (taken ? 3 : op >= 0x14 ? 3 : 4));
    }
  for (auto [word, taken] :
       {std::pair{imm(1, 1, 1, 2), true}, std::pair{imm(1, 1, 0, 2), false},
        std::pair{imm(6, 1, 0, 2), false}, std::pair{imm(7, 1, 0, 2), true}}) {
    m.protection.clear();
    auto p = ready(m, module({word, 0, imm(9, 0, 3, 7), imm(9, 0, 4, 11)}));
    m.context.gpr[1] = 1;
    m.context.gpr[3] = 0;
    run(m, p, m.env());
    CHECK(m.context.gpr[3] == (taken ? 0 : 7));
  }
  m.protection.clear();
  auto p = ready(m, module({0x0c000403, imm(9, 31, 2, 0), imm(9, 0, 3, 99),
                            imm(9, 0, 4, 11)}));
  m.context.gpr[31] = high;
  run(m, p, m.env());
  CHECK(m.context.gpr[31] == (high | 0x1008));
  CHECK(m.context.gpr[2] == 0x1008);
  m.protection.clear();
  p = ready(m,
            module({r(8, 1, 0, 0), imm(9, 0, 1, 0x7777), 0, imm(9, 0, 3, 11)}));
  m.context.gpr[1] = 0x100c;
  run(m, p, m.env());
  CHECK(m.context.gpr[3] == 11);
  CHECK(m.context.gpr[1] == 0x7777);
}
TEST_CASE("Delay-slot fallback and failure preserve latched control and "
          "committed link") {
  Machine m;
  auto p = ready(m, module({0x0c000403, imm(0x23, 1, 2), 0, 0}));
  m.context.gpr[1] = 0x4001;
  m.context.gpr[31] = high;
  auto out = run(m, p, m.env());
  CHECK(out.fault == Fault::address_load);
  CHECK(out.retired == 1);
  CHECK(m.context.pc == 0x1004);
  CHECK(m.context.branch_pc == 0x1000);
  CHECK(m.context.captured_target == 0x100c);
  CHECK(m.context.gpr[31] == (high | 0x1008));
  m.context.gpr[1] = 0x4000;
  m.bits(0x4000, 42);
  out = run(m, p, m.env());
  CHECK(out.retired == 2);
  CHECK(m.context.gpr[2] == 42);
  CHECK(m.context.gpr[31] == (high | 0x1008));
  // Enter directly at an AOT-published slot; the branch and link are not
  // replayed.
  m.protection.clear();
  p = ready(m, module({r(8, 1, 0, 0), imm(9, 0, 1, 7), 0, imm(9, 0, 3, 13)}));
  m.context.pc = 0x1004;
  m.context.branch_pc = 0x1000;
  m.context.control_flags = 7;
  m.context.after_delay_pc = 0x100c;
  m.context.captured_target = 0x100c;
  m.context.gpr[31] = high | 99;
  out = run(m, p, m.env());
  CHECK(out.retired == 2);
  CHECK(m.context.gpr[3] == 13);
  CHECK(m.context.gpr[31] == (high | 99));
  m.context.pc = 0x1004;
  m.context.branch_pc = 0x1000;
  m.context.control_flags = 7;
  m.context.after_delay_pc = 0x100c;
  m.context.captured_target = 0x10000100cULL;
  out = run(m, p, m.env());
  CHECK(out.retired == 1);
  CHECK(out.fault == Fault::instruction_fetch);
  CHECK(out.bad_address == 0x10000100cULL);
  CHECK(m.context.gpr[1] == 7);
}
TEST_CASE("Restricted slots and unsupported CPU/VU functionality stop before "
          "effects") {
  Machine m;
  auto p = ready(m, module({0x08000403, 0x08000403, 0, 0}));
  auto out = run(m, p, m.env());
  CHECK(out.reason == ExitReason::unsupported);
  CHECK(out.retired == 1);
  CHECK(m.context.pc == 0x1004);
  for (auto word :
       {0x42000018U, 0x42000038U, 0x42000039U, 0x40026000U, 0x40826000U}) {
    m.protection.clear();
    p = ready(m, module({word}));
    auto before = m.context;
    out = run(m, p, m.env());
    CHECK(out.reason == ExitReason::unsupported);
    CHECK(out.retired == 0);
    CHECK(std::memcmp(&before, &m.context, sizeof(before)) == 0);
  }
  CHECK(supports_opcode(O::ADDA_S));
  for (auto opcode : {O::VSUB, O::VIADD, O::VSQI, O::VISWR})
    CHECK(supports_opcode(opcode));
  CHECK(supports_opcode(O::CFC2));
}
TEST_CASE("MMIO is context-free and failures do not commit or widen partial "
          "merge transfers") {
  Machine m;
  auto p = ready(m, module({imm(0x24, 1, 0), imm(0x28, 1, 2)}));
  Device device;
  device.view = m.view;
  device.value = 0xff;
  Environment e{
      &device.view, {read_mmio, write_mmio, test_clock_v2}, nullptr, nullptr};
  m.context.gpr[1] = 0xb000f180;
  m.context.gpr[2] = 0x1234;
  auto out = run(m, p, e);
  CHECK(out.retired == 2);
  CHECK(device.reads == 1);
  CHECK(device.writes == 1);
  CHECK(device.address == 0x1000f180);
  CHECK(device.width == 1);
  CHECK(device.value == 0x34);
  CHECK(m.context.gpr[0] == 0);
  m.protection.clear();
  p = ready(m, module({imm(0x23, 1, 3)}));
  device.view = m.view;
  device.status = 99;
  m.context.gpr[1] = 0x1000f130;
  m.context.gpr[3] = high | 13;
  out = run(m, p, e);
  CHECK(out.reason == ExitReason::host_failure);
  CHECK(out.retired == 0);
  CHECK(m.context.pc == 0x1000);
  CHECK(m.context.gpr[3] == (high | 13));
  device.status = 0;
  device.value = B128(~0ULL);
  out = run(m, p, e);
  CHECK(out.retired == 1);
  CHECK(m.context.gpr[3] == (high | ~0ULL));
  for (unsigned op : {0x22U, 0x26U, 0x2aU, 0x2eU}) {
    m.protection.clear();
    p = ready(m, module({imm(op, 1, 3, 1)}));
    device.view = m.view;
    m.context.gpr[1] = 0x1000f130;
    const auto calls = device.reads + device.writes;
    out = run(m, p, e);
    CHECK(out.reason == ExitReason::unsupported);
    CHECK(out.retired == 0);
    CHECK(device.reads + device.writes == calls);
  }
}
TEST_CASE("Syscall transport commits once, reloads registers and retains "
          "Pending without replay") {
  Machine m;
  auto p = ready(m, module({0x000abc0c, imm(9, 0, 5, 7)}));
  Service service;
  m.context.gpr[3] = 4;
  m.context.gpr[4] = 0x12345678;
  m.context.gpr[2] = high;
  auto out = run(m, p, env(m, service));
  CHECK(out.retired == 2);
  CHECK(service.calls == 1);
  CHECK(service.code == (0xabc0c >> 6));
  CHECK(service.selector == 4);
  CHECK(service.argument == 0x12345678);
  CHECK(service.observed == &m.context);
  CHECK(m.context.gpr[2] == (high | 42));
  CHECK(m.context.gpr[0] == 0);
  m.context.pc = 0x1000;
  service.progress = 2;
  service.action = 1;
  out = run(m, p, env(m, service));
  CHECK(out.retired == 0);
  CHECK(m.context.pc == 0x1000);
  CHECK(m.context.pending_operation == 99);
  const auto calls = service.calls;
  out = run(m, p, env(m, service));
  CHECK(out.reason == ExitReason::unsupported);
  CHECK(service.calls == calls);
  m.context.pending_operation = 0;
  service.progress = 0;
  service.action = 3;
  out = run(m, p, env(m, service));
  CHECK(out.reason == ExitReason::unsupported);
  CHECK(out.retired == 0);
  CHECK(m.context.pc == 0x1000);
  service.progress = 1;
  service.action = 5;
  out = run(m, p, env(m, service));
  CHECK(out.reason == ExitReason::terminated);
  CHECK(out.retired == 1);
  CHECK(m.context.pc == 0x1004);
}
TEST_CASE("Completed syscall in a slot consumes the captured branch once and "
          "invalid replies stop") {
  Machine m;
  auto p = ready(m, module({0x08000403, 0xc, 0, 0}));
  Service service;
  service.action = 1;
  auto out = run(m, p, env(m, service));
  CHECK(out.retired == 2);
  CHECK(m.context.pc == 0x100c);
  CHECK(m.context.control_flags == 0);
  CHECK(service.pc == 0x1004);
  CHECK(service.control == 3);
  CHECK(service.target == 0x100c);
  for (unsigned defect : {1U, 3U}) {
    m.context.pc = 0x1004;
    m.context.branch_pc = 0x1000;
    m.context.control_flags = 3;
    m.context.after_delay_pc = 0x100c;
    m.context.captured_target = 0x100c;
    service.defect = defect;
    out = run(m, p, env(m, service));
    CHECK(out.reason == ExitReason::host_failure);
    CHECK(out.retired == 0);
    CHECK(m.context.pc == 0x1004);
    m.context.context_id = 9;
  }
  m.context.pc = 0x1004;
  m.context.branch_pc = 0x1000;
  m.context.control_flags = 3;
  m.context.after_delay_pc = 0x100c;
  m.context.captured_target = 0x100c;
  service.defect = 2;
  service.action = 0;
  out = run(m, p, env(m, service));
  CHECK(out.reason == ExitReason::dispatch);
  CHECK(out.retired == 1);
  CHECK(m.context.pc == 0x1008);
}
TEST_CASE("Explicit instruction limits and abstract execution costs preserve "
          "resumable boundaries") {
  Machine m;
  auto p = ready(m, module({imm(9, 3, 3, 1), 0x08000400, 0}));
  std::array<std::uint64_t, 7> costs{};
  costs[1] = 2;
  costs[3] = 5;
  auto out = run(m, p, m.env(), {2, &costs});
  CHECK(out.reason == ExitReason::instruction_limit);
  CHECK(out.retired == 2);
  CHECK(m.context.pc == 0x1008);
  CHECK(m.context.control_flags == 3);
  CHECK(m.context.published_cost == 7);
  out = run(m, p, m.env(), {1, &costs});
  CHECK(out.retired == 1);
  CHECK(m.context.pc == 0x1000);
  CHECK(m.context.published_cost == 9);
  m.context.published_cost = ~0ULL;
  out = run(m, p, m.env(), {1, &costs});
  CHECK(out.reason == ExitReason::host_failure);
  CHECK(out.retired == 0);
  CHECK(m.context.gpr[3] == 1);
}
TEST_CASE("Code stores abort before mutation for every width and through guest "
          "aliases") {
  for (unsigned op :
       {0x28U, 0x29U, 0x2bU, 0x3fU, 31U, 0x2aU, 0x2eU, 0x2cU, 0x2dU}) {
    const unsigned offset = op == 0x2a ? 3 : op == 0x2c ? 7 : 0;
    Machine m;
    auto p = ready(m, module({imm(op, 1, 2, offset), 0, 0, 0}));
    m.context.gpr[1] = 0xa0001000;
    m.context.gpr[2] = 0;
    for (unsigned i = 0; i < 16; ++i)
      m.context.gpr[2] |= B128(m.ram[0x1000 + i]) << (8 * i);
    // The selected bytes equal their original values; every write still traps.
    const auto child = fork();
    REQUIRE(child >= 0);
    if (!child) {
      signal(SIGILL, SIG_DFL);
      auto result = execute(p, m.context, m.env());
      (void)result;
      _exit(99);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGILL);
  }
}
TEST_CASE("Fresh serial IR runs independently and preserves the full guest "
          "exit result") {
  const char *path = std::getenv("REEMOTION_TEST_ELF");
  REQUIRE(path);
  auto elf = aot::read_ps2_elf(path);
  REQUIRE(elf);
  auto m = ir::lift_elf(*elf);
  REQUIRE(m);
  auto wire = ir::serialize_module(*m);
  REQUIRE(wire);
  auto independent = ir::parse_module(*wire);
  REQUIRE(independent);
  auto result = runtime::execute_serial_ir(std::move(*independent));
  REQUIRE(result);
  CHECK(result->used_interpreter);
  CHECK(result->interpreted_retired > 0);
  CHECK(result->exit_code == 0);
  CHECK(result->output == "Hello ReEmotion!\r\n");
  CHECK(result->status_reads == result->transmitted_bytes);
  CHECK(result->context.gpr[0] == 0);
}
TEST_CASE(
    "Memory interpreter observes fresh bytes aliases and fetch permissions") {
  auto source = module({imm(9, 0, 2, 1), imm(9, 2, 2, 1), 0});
  auto image = ir::describe_guest_image(source);
  REQUIRE(image);
  Machine machine;
  machine.install(source);
  auto first = execute_memory(*image, machine.context, machine.env(), {1});
  REQUIRE(first);
  CHECK(first->retired == 1);
  CHECK(low(machine.context.gpr[2]) == 1);
  // Raw execution observes current memory rather than an offline decode cache.
  machine.bits(0x1004, imm(9, 2, 2, 5), 4);
  machine.context.pc = 0xa0001004;
  auto second = execute_memory(*image, machine.context, machine.env(), {1});
  REQUIRE(second);
  CHECK(second->retired == 1);
  CHECK(low(machine.context.gpr[2]) == 6);
  machine.bits(0x1008, 0x00000001, 4);
  machine.context.pc = 0x1008;
  auto unsupported = execute_memory(*image, machine.context, machine.env());
  REQUIRE(unsupported);
  CHECK(unsupported->reason == ExitReason::unsupported);
  CHECK(unsupported->retired == 0);
  CHECK(machine.context.pc == 0x1008);
  auto no_execute = *image;
  for (auto &range : no_execute.mapping.stages[0].ranges)
    range.flags &= ~1U;
  runtime::MappingBinding denied_mapping(no_execute.mapping);
  machine.view.mapping = &denied_mapping.state;
  auto denied = execute_memory(no_execute, machine.context, machine.env());
  REQUIRE(denied);
  CHECK(denied->fault == Fault::instruction_fetch);
  CHECK(denied->retired == 0);
  machine.view.mapping = &machine.view.binding.state;
  image->regions[0].guest_start = 0x1000f130;
  image->regions[0].flags = 7;
  machine.context.pc = 0x1000f130;
  auto device = execute_memory(*image, machine.context, machine.env());
  REQUIRE(device);
  CHECK(device->fault == Fault::instruction_fetch);
}
TEST_CASE(
    "Explicit guest return gates validate full targets and finish slots") {
  constexpr std::uint32_t gate = 0xfffffff0;
  const auto source = module({r(8, 31, 0, 0), imm(9, 0, 31, 42)});
  auto image = ir::describe_guest_image(source);
  auto canonical = prepare(source);
  REQUIRE(image);
  REQUIRE(canonical);
  for (bool raw : {false, true}) {
    Machine machine;
    machine.install(source);
    machine.context.gpr[31] = sx(gate);
    RunOptions options;
    options.return_pc = gate;
    options.instruction_limit = 1;
    auto invoke = [&] {
      return raw ? execute_memory(*image, machine.context, machine.env(),
                                  options)
                 : execute(*canonical, machine.context, machine.env(), options);
    };
    auto prefix = invoke();
    REQUIRE(prefix);
    CHECK(prefix->reason == ExitReason::instruction_limit);
    CHECK(prefix->retired == 1);
    CHECK(machine.context.pc == 0x1004);
    CHECK(machine.context.captured_target == sx(gate));
    options.instruction_limit = 0;
    auto returned = invoke();
    REQUIRE(returned);
    CHECK(returned->reason == ExitReason::dispatch);
    CHECK(returned->retired == 1);
    CHECK(machine.context.pc == gate);
    CHECK(low(machine.context.gpr[31]) == 42);
    CHECK((machine.context.control_flags & 1) == 0);
    returned = invoke();
    REQUIRE(returned);
    CHECK(returned->retired == 0);
    // Sharing the gate's low32 does not admit an invalid B64 indirect target.
    machine.install(source);
    machine.context.gpr[31] = 0x1fffffff0ULL;
    auto bad = invoke();
    REQUIRE(bad);
    CHECK(bad->fault == Fault::instruction_fetch);
    CHECK(bad->retired == 2);
    CHECK(bad->bad_address == 0x1fffffff0ULL);
    machine.install(source);
    machine.context.pc = gate - 1;
    options.return_pc = gate - 1;
    bad = invoke();
    REQUIRE(bad);
    CHECK(bad->fault == Fault::instruction_fetch);
    CHECK(bad->retired == 0);
  }
}
#ifdef REEMOTION_TEST_NATIVE_IR
namespace {
std::vector<std::byte> package(const ir::Module &m) {
  auto object = reemotion::test::compile_object(m, {aot::LlvmOptimization::o3});
  INFO((object ? "" : object.error().message));
  REQUIRE(object);
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  return std::move(*linked);
}
} // namespace
TEST_CASE("Constant JR remains native and commits its slot exactly once") {
  auto m = module({imm(9, 0, 1, 0x1014), r(8, 1, 0, 0), imm(9, 0, 4, 42),
                   imm(9, 0, 2, 99), imm(9, 0, 4, 99), imm(9, 0, 3, 4), 0xc});
  const auto bytes = package(m);
  auto native = runtime::execute_serial_package(
      bytes, {runtime::SerialEngine::automatic, {}});
  REQUIRE(native);
  CHECK_FALSE(native->used_interpreter);
  CHECK(native->exit_code == 42);
  auto automatic = runtime::execute_serial_package(bytes);
  REQUIRE(automatic);
  CHECK(automatic->exit_code == 42);
  CHECK_FALSE(automatic->used_interpreter);
  CHECK(automatic->interpreted_retired == 0);
  CHECK(automatic->context.gpr[2] == 0);
  auto interpreted = runtime::execute_serial_package(
      bytes, {runtime::SerialEngine::interpreter, {}});
  REQUIRE(interpreted);
  CHECK(interpreted->interpreted_retired == 5);
  CHECK(interpreted->context.pc == automatic->context.pc);
  CHECK(interpreted->context.gpr[4] == automatic->context.gpr[4]);
  CHECK(interpreted->clock.cost_units == native->clock.cost_units);
}
TEST_CASE(
    "Native unknown target executes initialized code absent from offline IR") {
  ir::SourceImage image;
  for (auto word : {imm(9, 0, 1, 0x1014), r(8, 1, 0, 0), imm(9, 0, 4, 42),
                    0xffffffffU, 0xffffffffU, imm(9, 0, 3, 4), 0xcU})
    for (unsigned i = 0; i < 4; ++i)
      image.bytes.push_back(std::byte(word >> (i * 8)));
  image.regions.push_back({0x1000, 28, 0, 28, 7, 4, 0x1000});
  const ir::CodeRange compiled{0x1000, 12};
  auto lifted = ir::lift_image(std::move(image), 0x1000, {&compiled, 1});
  REQUIRE(lifted);
  REQUIRE(lifted->instructions.size() == 3);
  const auto bytes = package(*lifted);
  auto automatic = runtime::execute_serial_package(bytes);
  REQUIRE_MESSAGE(automatic, (automatic ? "" : automatic.error().message));
  CHECK(automatic->exit_code == 42);
  CHECK(automatic->interpreted_retired == 2);
  CHECK(automatic->clock.cost_units == 45);
  auto forced = runtime::execute_serial_package(
      bytes, {runtime::SerialEngine::interpreter, {}});
  REQUIRE(forced);
  CHECK(forced->context.pc == automatic->context.pc);
  CHECK(forced->clock.cost_units == automatic->clock.cost_units);
  CHECK(automatic->used_interpreter);
}
TEST_CASE("NotStarted syscall handoff retries the same unaccepted sequence "
          "from native into IR") {
  Machine m;
  const auto source = module({0xc});
  auto p = ready(m, source);
  const auto bytes = package(source);
  Service service;
  service.progress = 0;
  service.action = 1;
  auto loaded =
      runtime::load_host_package(bytes, {read_mmio, write_mmio, test_clock_v2},
                                 reemotion::runtime::HleExports{syscall});
  REQUIRE(loaded);
  REQUIRE(loaded->entry());
  m.context.gpr[2] = high | 17;
  CHECK(invoke_entry(loaded->entry(), &m.view, &m.context,
                     reinterpret_cast<ReEmotionHleMachine *>(&service)) == 1);
  CHECK(service.sequence == 1);
  CHECK(m.context.service_sequence == 0);
  CHECK(m.context.pc == 0x1000);
  CHECK(m.context.gpr[2] == (high | 17));
  service.progress = 1;
  service.action = 5;
  auto out = run(m, p, env(m, service));
  CHECK(out.reason == ExitReason::terminated);
  CHECK(out.retired == 1);
  CHECK(service.calls == 2);
  CHECK(service.sequence == 1);
  CHECK(m.context.service_sequence == 1);
  CHECK(m.context.gpr[2] == (high | 42));
  m.context.pc = 0x1000;
  m.context.service_sequence = ~0ULL;
  const auto calls = service.calls;
  CHECK(invoke_entry(loaded->entry(), &m.view, &m.context,
                     reinterpret_cast<ReEmotionHleMachine *>(&service)) == 4);
  CHECK(service.calls == calls);
  CHECK(m.context.service_sequence == ~0ULL);
  auto stopped = run(m, p, env(m, service));
  CHECK(stopped.reason == ExitReason::host_failure);
  CHECK(stopped.retired == 0);
  CHECK(service.calls == calls);
}
TEST_CASE(
    "AOT to IR to AOT preserves registers RAM and ordered device effects") {
  const auto source = module(
      {imm(9, 10, 10, 1), imm(0x28, 5, 10), 0, r(8, 1, 0, 0), imm(0x28, 2, 4),
       0, 0, 0, imm(9, 11, 11, 1), imm(0x28, 6, 11), imm(4, 0, 0, 0xfff5), 0});
  const auto bytes = package(source);
  auto loaded =
      runtime::load_host_package(bytes, {read_mmio, write_mmio, test_clock_v2});
  REQUIRE(loaded);
  REQUIRE(loaded->entry());
  Machine m, reference;
  auto p = ready(m, source);
  auto reference_program = ready(reference, source);
  for (auto *c : {&m.context, &reference.context}) {
    // Caller-provided target has no offline initializer or local constant
    // producer. This genuinely exercises native/raw continuation boundaries.
    c->gpr[1] = 0x1020;
    c->gpr[2] = 0x1000f180;
    c->gpr[4] = 'X';
    c->gpr[5] = 0x5000;
    c->gpr[6] = 0x5001;
  }
  Device native_device, reference_device;
  native_device.view = m.view;
  reference_device.view = reference.view;
  CHECK(invoke_entry(loaded->entry(), &native_device.view, &m.context) == 1);
  CHECK(m.context.control_flags == 6);
  CHECK(m.context.captured_target == 0x1020);
  Environment e{&native_device.view,
                {read_mmio, write_mmio, test_clock_v2},
                nullptr,
                nullptr};
  auto handoff = run(m, p, e, {4, nullptr});
  CHECK(handoff.reason == ExitReason::instruction_limit);
  CHECK(m.context.pc == 0x1000);
  CHECK(m.context.control_flags == 0);
  CHECK(invoke_entry(loaded->entry(), &native_device.view, &m.context) == 1);
  Environment reference_env{&reference_device.view,
                            {read_mmio, write_mmio, test_clock_v2},
                            nullptr,
                            nullptr};
  const auto baseline =
      run(reference, reference_program, reference_env, {14, nullptr});
  CHECK(baseline.reason == ExitReason::instruction_limit);
  CHECK(m.context.pc == reference.context.pc);
  CHECK(m.context.published_cost == reference.context.published_cost);
  CHECK(std::memcmp(m.context.gpr, reference.context.gpr,
                    sizeof(m.context.gpr)) == 0);
  CHECK(std::memcmp(m.ram.data(), reference.ram.data(), m.ram.size()) == 0);
  CHECK(m.ram[0x5000] == 2);
  CHECK(m.ram[0x5001] == 1);
  CHECK(native_device.writes == 2);
  CHECK(reference_device.writes == 2);
  CHECK(native_device.log == reference_device.log);
  CHECK(native_device.log[0] == 'X');
  CHECK(native_device.log[1] == 'X');
}
TEST_CASE("Fresh serial native and IR execution agree at the terminal "
          "observation boundary") {
  const char *path = std::getenv("REEMOTION_TEST_HOST_ELF");
  REQUIRE(path);
  auto file = std::ifstream(path, std::ios::binary | std::ios::ate);
  REQUIRE(file);
  auto size = file.tellg();
  REQUIRE(size > 0);
  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  file.seekg(0);
  file.read(reinterpret_cast<char *>(bytes.data()), size);
  REQUIRE(file);
  auto native = runtime::execute_serial_package(
      bytes, {runtime::SerialEngine::automatic, {}});
  auto interpreted = runtime::execute_serial_package(
      bytes, {runtime::SerialEngine::interpreter, {}});
  REQUIRE(native);
  REQUIRE(interpreted);
  CHECK(native->exit_code == interpreted->exit_code);
  CHECK(native->output == interpreted->output);
  CHECK(native->status_reads == interpreted->status_reads);
  CHECK(native->transmitted_bytes == interpreted->transmitted_bytes);
  CHECK(native->context.pc == interpreted->context.pc);
  CHECK(std::memcmp(&native->context, &interpreted->context,
                    sizeof(native->context)) == 0);
}
#endif

TEST_CASE("COP1 IR execution owns FPR and ACC writes and preserves unrelated "
          "CPU state") {
  struct Vector {
    std::uint32_t word, expected;
    bool acc;
  };
  const Vector vectors[]{
      {0x46041880, 0x40800000, false}, {0x46041881, 0xbf800000, false},
      {0x46041882, 0x40700000, false}, {0x46041883, 0x3f199999, false},
      {0x46041818, 0x40800000, true},  {0x46041819, 0xbf800000, true},
      {0x4604181a, 0x40700000, true},  {0x4604189c, 0x40a00000, false},
      {0x4604189d, 0xc0200000, false}, {0x4604181e, 0x40a00000, true},
      {0x4604181f, 0xc0200000, true},  {0x46001886, 0x3fc00000, false},
      {0x46001885, 0x3fc00000, false}, {0x46001887, 0xbfc00000, false},
      {0x460418a8, 0x40200000, false}, {0x460418a9, 0x3fc00000, false}};
  Machine m;
  for (const auto &v : vectors) {
    CAPTURE(v.word);
    m.protection.clear();
    auto p = ready(m, module({v.word}));
    m.context.fpr[2] = 0x12345678;
    m.context.fpr[3] = 0x3fc00000;
    m.context.fpr[4] = 0x40200000;
    m.context.fpu_acc = 0x3fa00000;
    m.context.gpr[2] = high | 17;
    m.context.fcsr = 0x830078;
    auto before = m.context;
    auto out = run(m, p, m.env());
    CHECK(out.retired == 1);
    CHECK(out.reason == ExitReason::dispatch);
    CHECK((v.acc ? m.context.fpu_acc : m.context.fpr[2]) == v.expected);
    CHECK(m.context.fpr[3] == before.fpr[3]);
    CHECK(m.context.fpr[4] == before.fpr[4]);
    CHECK((v.acc ? m.context.fpr[2] : m.context.fpu_acc) ==
          (v.acc ? before.fpr[2] : before.fpu_acc));
    CHECK(m.context.gpr[2] == before.gpr[2]);
    CHECK((m.context.fcsr & 0x800078) == 0x800078);
  }
  // fd aliases fs: capture all inputs before writing the destination.
  m.protection.clear();
  auto p = ready(m, module({0x460318c0}));
  m.context.fpr[3] = 0x3f800000;
  run(m, p, m.env());
  CHECK(m.context.fpr[3] == 0x40000000);
  // FPR0 is writable; only GPR0 is the integer zero register.
  m.protection.clear();
  p = ready(m, module({0x46041800}));
  m.context.fpr[3] = 0x3f800000;
  m.context.fpr[4] = 0x40000000;
  run(m, p, m.env());
  CHECK(m.context.fpr[0] == 0x40400000);
  CHECK(m.context.gpr[0] == 0);
}

TEST_CASE("COP1 control reads fixed bits and selected revision while writes "
          "mask reserved bits") {
  Machine m;
  auto p = ready(m, module({0x44c2f800, 0x4443f800, 0x44440000, 0x4440f800}));
  m.context.gpr[2] = high | ~0ULL;
  m.context.gpr[3] = high;
  m.context.gpr[4] = high;
  const auto out = run(m, p, m.env());
  CHECK(out.retired == 4);
  CHECK(m.context.fcsr == ps2::fcsr_writable);
  CHECK(m.context.gpr[3] == (high | 0x0183c079));
  CHECK(m.context.gpr[4] == (high | 0x2e00));
  CHECK(m.context.gpr[0] == 0);
  m.context.pc = 0x1000;
  m.context.gpr[2] = 0;
  run(m, p, m.env());
  CHECK(m.context.fcsr == 0);
  CHECK(low(m.context.gpr[3]) == 0x01000001);
}

TEST_CASE("COP1 cause flags are overwritten by class and sticky flags survive "
          "later success") {
  Machine m;
  auto p = ready(m, module({0x46041880, 0x46000005}));
  m.context.fpr[3] = m.context.fpr[4] = 0x7f7fffff;
  m.context.fcsr = 0x830008;
  auto out = run(m, p, m.env(), {1, nullptr});
  CHECK(out.reason == ExitReason::instruction_limit);
  CHECK(m.context.fpr[2] == 0x7f7fffff);
  CHECK(m.context.fcsr == 0x838018);
  out = run(m, p, m.env());
  CHECK(out.retired == 1);
  CHECK(m.context.fcsr == 0x830018);
  m.protection.clear();
  p = ready(m, module({0x46041883}));
  m.context.fpr[3] = 0;
  m.context.fpr[4] = 0;
  m.context.fcsr = 0x81c030;
  run(m, p, m.env());
  CHECK(m.context.fcsr == 0x82c070);
  CHECK(m.context.fpr[2] == 0x7f7fffff);
  m.context.pc = 0x1000;
  m.context.fpr[3] = m.context.fpr[4] = 0x3f800000;
  run(m, p, m.env());
  CHECK(m.context.fcsr == 0x80c070);
  m.protection.clear();
  p = ready(m, module({0x46041834}));
  m.context.fpr[3] = 0x3f800000;
  m.context.fpr[4] = 0x40000000;
  run(m, p, m.env());
  CHECK(m.context.fcsr == 0x80c070);
  m.context.pc = 0x1000;
  m.context.fpr[3] = 0x40400000;
  run(m, p, m.env());
  CHECK(m.context.fcsr == 0xc070);
}

TEST_CASE("COP1 branches latch condition before slot writes and likely "
          "branches annul only untaken slots") {
  Machine m;
  for (auto prefix : {0x45000000U, 0x45010000U, 0x45020000U, 0x45030000U})
    for (bool condition : {false, true}) {
      m.protection.clear();
      auto p = ready(m, module({prefix | 2, 0x44c2f800, imm(9, 0, 3, 17),
                                imm(9, 0, 4, 23)}));
      m.context.fcsr = condition ? 1U << 23 : 0;
      m.context.gpr[2] = condition ? 0 : 1U << 23;
      m.context.gpr[3] = 0;
      m.context.gpr[4] = 0;
      const bool taken = bool(prefix & 0x10000) == condition;
      auto out = run(m, p, m.env());
      CHECK(out.reason == ExitReason::dispatch);
      CHECK(m.context.gpr[3] == (taken ? 0 : 17));
      CHECK(m.context.gpr[4] == 23);
      CHECK(out.retired == (taken ? 3 : (prefix & 0x20000) ? 3 : 4));
      CHECK(bool(m.context.fcsr & (1U << 23)) ==
            ((!taken && (prefix & 0x20000)) ? condition : !condition));
    }
  // Resume a captured branch slot without testing the now-changed condition
  // again.
  m.protection.clear();
  auto p = ready(m, module({0x45010002, imm(0x23, 1, 2), imm(9, 0, 3, 17),
                            imm(9, 0, 4, 23)}));
  m.context.fcsr = 1U << 23;
  m.context.gpr[1] = 0x4001;
  m.context.gpr[3] = m.context.gpr[4] = 0;
  auto out = run(m, p, m.env());
  CHECK(out.retired == 1);
  CHECK(out.fault == Fault::address_load);
  CHECK(m.context.captured_target == 0x100c);
  m.context.fcsr = 0;
  m.context.gpr[1] = 0x4000;
  m.bits(0x4000, 42);
  out = run(m, p, m.env());
  CHECK(out.retired == 2);
  CHECK(m.context.gpr[2] == 42);
  CHECK(m.context.gpr[3] == 0);
  CHECK(m.context.gpr[4] == 23);
}

TEST_CASE("COP1 arithmetic control and branches require materialized usable "
          "state before effects") {
  Machine m;
  for (auto word :
       {0x46041880U, 0x46041818U, 0x46041830U, 0x46040084U, 0x468018a0U,
        0x460018a4U, 0x44c2f800U, 0x44420000U, 0x45010000U}) {
    m.protection.clear();
    auto p = ready(m, module({word, 0}));
    m.context.fpr[3] = 0x3f800000;
    m.context.fpr[4] = 0x40000000;
    m.context.state_features = 7;
    const auto before = m.context;
    auto e = m.env();
    e.cop1 = Cop1Access::disabled;
    auto out = run(m, p, e);
    CHECK(out.retired == 0);
    CHECK(out.fault == Fault::coprocessor_unusable);
    CHECK(out.detail_code == 1);
    CHECK(std::memcmp(&before, &m.context, sizeof(before)) == 0);
    e.cop1 = Cop1Access::unknown;
    out = run(m, p, e);
    CHECK(out.reason == ExitReason::unsupported);
    CHECK(out.retired == 0);
    m.context.state_features = 3;
    out = run(m, p, m.env());
    CHECK(out.reason == ExitReason::unsupported);
    CHECK(out.retired == 0);
  }
}

TEST_CASE("Standalone COP1 IR runs mixed integer float and memory instructions "
          "after roundtrip") {
  auto source = module({0x3c013fc0, 0x44811800, 0x3c014020, 0x44812000,
                        0x46041880, 0x460010a4, 0x44021000, 0xe4a20000});
  const auto binary = ir::serialize_module(source);
  REQUIRE(binary);
  source = ir::Module{};
  auto restored = ir::parse_module(*binary);
  REQUIRE(restored);
  Machine m;
  auto p = ready(m, std::move(*restored));
  m.context.gpr[2] = high;
  m.context.gpr[5] = 0x5000;
  auto out = run(m, p, m.env());
  CHECK(out.reason == ExitReason::dispatch);
  CHECK(out.retired == 8);
  CHECK(m.context.fpr[3] == 0x3fc00000);
  CHECK(m.context.fpr[4] == 0x40200000);
  CHECK(m.context.fpr[2] == 4);
  CHECK(m.context.gpr[2] == (high | 4));
  CHECK(m.read_bits(0x5000, 4) == 4);
  CHECK(m.context.fcsr == 0);
  CHECK(m.context.pc == 0x1020);
}

TEST_CASE("SDL MADD PLZCW PMFHL and TEQ execute precise CPU semantics") {
  Machine m;
  auto p = ready(m, module({0x70221800}));
  m.context.gpr[1] = UINT64_MAX;
  m.context.gpr[2] = 2;
  m.context.gpr[3] = B128(0x1122334455667788ULL) << 64;
  m.context.lo0 = 1;
  m.context.hi0 = 0;
  m.context.lo1 = 0xaabbccdd11223344ULL;
  m.context.hi1 = 0xffeeddcc55667788ULL;
  auto out = run(m, p, m.env());
  CHECK(out.retired == 1);
  CHECK(m.context.lo0 == UINT64_MAX);
  CHECK(m.context.hi0 == UINT64_MAX);
  CHECK(m.context.gpr[3] == ((B128(0x1122334455667788ULL) << 64) | UINT64_MAX));
  CHECK(m.context.lo1 == 0xaabbccdd11223344ULL);
  CHECK(m.context.hi1 == 0xffeeddcc55667788ULL);

  m.protection.clear();
  p = ready(m, module({0x70001830}));
  m.context.lo0 = 0x1234567801020304ULL;
  m.context.hi0 = 0x1234567805060708ULL;
  out = run(m, p, m.env());
  CHECK(m.context.gpr[3] ==
        ((B128(0x5566778811223344ULL) << 64) | 0x0506070801020304ULL));
  for (auto [input, expected] : std::array<std::pair<uint64_t, uint64_t>, 4>{
           {{0, 0x0000001f0000001fULL},
            {UINT64_MAX, 0x0000001f0000001fULL},
            {0x000fff0fff0ff00fULL, 0x0000000b00000007ULL},
            {0x800000007fffffffULL, 0}}}) {
    m.protection.clear();
    p = ready(m, module({0x70200804})); // overlapping source/destination
    m.context.gpr[1] = (B128(0xfedcba9876543210ULL) << 64) | input;
    out = run(m, p, m.env());
    CHECK(m.context.gpr[1] == ((B128(0xfedcba9876543210ULL) << 64) | expected));
  }
  for (bool equal : {false, true}) {
    m.protection.clear();
    p = ready(m, module({0x002203f4}));
    m.context.gpr[1] = (B128(11) << 64) | 7;
    m.context.gpr[2] = (B128(12) << 64) | (equal ? 7 : 8);
    const auto before = m.context;
    out = run(m, p, m.env());
    CHECK(out.retired == (equal ? 0 : 1));
    CHECK(out.reason ==
          (equal ? ExitReason::guest_fault : ExitReason::dispatch));
    if (equal) {
      CHECK(out.fault == Fault::trap);
      CHECK(out.detail_code == 15);
      CHECK(std::memcmp(&before, &m.context, sizeof(before)) == 0);
    }
  }
  m.protection.clear();
  p = ready(m, module({0x10000001, 0x002203f4, 0}));
  m.context.gpr[1] = m.context.gpr[2] = 5;
  out = run(m, p, m.env());
  CHECK(out.retired == 1);
  CHECK(out.fault == Fault::trap);
  CHECK(m.context.pc == 0x1004);
  CHECK(m.context.branch_pc == 0x1000);
  CHECK(m.context.captured_target == 0x1008);
}

TEST_CASE("COP0 descriptors preserve widths and reject unsupported writes "
          "atomically") {
  Machine m;
  m.context.state_features |=
      REEMOTION_EE_COP1_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_BOUND;
  ReEmotionCop0StateV1 bank{2, 0x90010001, 0, 47, 0x89abcdef, {0, 0, 0}};
  ReEmotionMachineV1 owner{&m.view, nullptr, 0,     UINT64_MAX,
                           nullptr, 0,       &bank, 0};
  auto e = m.env();
  e.machine = &owner;
  e.mmio.clock = test_clock_v2;
  auto p = ready(m, module({0x40026000, 0x4003e000, 0x4000e000}));
  m.context.gpr[2] = m.context.gpr[3] = high;
  auto out = run(m, p, e);
  CHECK(out.retired == 3);
  CHECK(m.context.gpr[2] == (high | 0xffffffff90010001ULL));
  CHECK(m.context.gpr[3] == (high | 0xffffffff89abcdefULL));
  CHECK(m.context.gpr[0] == 0);
  for (auto [reg, bits, success] :
       std::array<std::tuple<unsigned, uint32_t, bool>, 6>{
           {{6, 0xffffffc7, true},
            {6, 48, false},
            {28, 0x76543210, true},
            {9, 77, false},
            {12, 0x60010001, true},
            {12, 0x60000010, true}}}) {
    m.protection.clear();
    p = ready(m, module({0x40820000U | (reg << 11)}));
    m.context.gpr[2] = high | bits;
    const auto before_bank = bank;
    const auto before_context = m.context;
    out = run(m, p, e);
    CHECK(out.retired == (success ? 1 : 0));
    if (!success) {
      CHECK(out.reason == ExitReason::unsupported);
      CHECK(std::memcmp(&bank, &before_bank, sizeof(bank)) == 0);
      CHECK(std::memcmp(&m.context, &before_context, sizeof(m.context)) == 0);
    } else if (reg == 6) {
      CHECK(bank.wired == 7);
      CHECK(bank.random == 47);
    } else if (reg == 28)
      CHECK(bank.tag_lo == bits);
    else {
      CHECK(bank.status == bits);
      CHECK((m.context.state_features & REEMOTION_EE_COP1_ACCESS_ENABLED) != 0);
      CHECK((m.context.state_features & REEMOTION_EE_COP2_ACCESS_ENABLED) != 0);
    }
  }
  bank.status = 0;
  // Unimplemented Count must not return a fabricated monotonic value.
  m.protection.clear();
  p = ready(m, module({0x40024800}));
  out = run(m, p, e);
  CHECK(out.reason == ExitReason::unsupported);
  CHECK(out.retired == 0);
  bank.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  out = run(m, p, e);
  CHECK(out.reason == ExitReason::host_failure);
  CHECK(out.retired == 0);
}

TEST_CASE("COP0 EI DI privilege predicate and unusable requests are distinct") {
  Machine m;
  ReEmotionCop0StateV1 bank{2, 0, 0, 47, 0, {0, 0, 0}};
  ReEmotionMachineV1 owner{&m.view, nullptr, 0,     UINT64_MAX,
                           nullptr, 0,       &bank, 0};
  auto e = m.env();
  e.machine = &owner;
  e.mmio.clock = test_clock_v2;
  for (uint32_t status : {0U, 1U, 8U, 16U, 0x20010U, 0x12U, 0x14U}) {
    m.protection.clear();
    auto p = ready(m, module({0x42000038, 0x40026000, 0x42000039}));
    bank.status = status;
    auto out = run(m, p, e);
    const bool permitted = (status & 0x20006) || !(status & 0x18);
    const bool usable = (status & 6) || !(status & 0x18);
    if (!usable) {
      CHECK(out.reason == ExitReason::guest_fault);
      CHECK(out.fault == Fault::coprocessor_unusable);
      CHECK(out.detail_code == 0);
      CHECK(out.retired == 1); // EI itself cannot raise CoprocessorUnusable.
      CHECK(bank.status == (permitted ? status | 0x10000 : status));
    } else {
      CHECK(out.retired == 3);
      CHECK(m.context.gpr[2] == (status | 0x10000));
      CHECK(bank.status == status);
    }
    // User/supervisor EI and DI still retire when they act as NOPs.
    m.protection.clear();
    p = ready(m, module({0x42000038, 0x42000039}));
    bank.status = status | 0x10000;
    out = run(m, p, e);
    CHECK(out.retired == 2);
    CHECK(bank.status == (permitted ? status : status | 0x10000));
  }
}

TEST_CASE(
    "EE mode eligibility checks complete B32 extents before translation") {
  ReEmotionCop0StateV1 bank{};
  bank.layout_id = REEMOTION_COP0_LAYOUT;
  bank.random = 47;
  ReEmotionMachineV1 machine{};
  machine.cop0 = &bank;
  struct Case {
    uint64_t address;
    uint32_t width;
    bool user, supervisor;
  };
  const Case cases[]{{0, 4, true, true},
                     {0x7fffffff, 1, true, true},
                     {0x7fffffff, 2, false, false},
                     {0x80000000, 4, false, false},
                     {0xffffffffa0000000ULL, 4, false, false},
                     {0xc0000000, 4, false, true},
                     {0xdfffffff, 1, false, true},
                     {0xdfffffff, 2, false, false},
                     {0xe0000000, 4, false, false},
                     {0xffffffff, 1, false, false}};
  for (auto c : cases) {
    bank.status = 0x10000010;
    CHECK(reemotion_ee_address_status(&machine, c.address, c.width) ==
          (c.user ? 0 : 2));
    bank.status = 0x10000008;
    CHECK(reemotion_ee_address_status(&machine, c.address, c.width) ==
          (c.supervisor ? 0 : 2));
    for (auto status : {0U, 0x12U, 0x14U}) {
      bank.status = status;
      CHECK(reemotion_ee_address_status(&machine, c.address, c.width) == 0);
    }
  }
  bank.status = 0;
  CHECK(reemotion_ee_address_status(&machine, 0xffffffff, 2) == 2);
  CHECK(reemotion_ee_address_status(&machine, 0x100001000ULL, 4) == 2);
  CHECK(reemotion_ee_address_status(&machine, 0xfffffffe80000000ULL, 4) == 2);
  CHECK(reemotion_ee_address_status(&machine, 0, 0) == 2);
  bank.reserved[0] = 1;
  CHECK(reemotion_ee_address_status(&machine, 0x1000, 4) == 4);
}
