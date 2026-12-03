#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "mapping_test_view.hpp"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/loader/host_loader.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#ifdef REEMOTION_TEST_NATIVE_SERIAL
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/llvm_lowering.hpp"
#endif
using namespace reemotion;
namespace {
ir::Module module(std::initializer_list<std::uint32_t> words) {
  ir::SourceImage image;
  for (auto word : words)
    for (unsigned i = 0; i < 4; ++i)
      image.bytes.push_back(std::byte(word >> (8 * i)));
  auto size = static_cast<std::uint32_t>(image.bytes.size());
  image.regions.push_back({0x1000, size, 0, size, 7, 4, 0x1000});
  const ir::CodeRange range{0x1000, size};
  auto result = ir::lift_image(std::move(image), 0x1000, {&range, 1});
  REQUIRE(result);
  return std::move(*result);
}
struct Device {
  TestMemoryView view{};
  std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(0x2000000);
  std::array<std::uint8_t, 4096> micro{}, data{};
  unsigned reads{}, writes{}, starts{}, reg{}, interlock{}, value{}, pc{},
      status{};
  unsigned vector_reads{}, vector_writes{}, memory_reads{}, memory_writes{},
      memory_status{};
  unsigned cmsar0{}, start_status{}, first_pc{};
  std::vector<std::array<std::uint32_t, 5>> macros;
  std::array<ReEmotionB128, 32> vf{};
  ReEmotionB128 memory_value{};
  Device() {
    view.ram = ram.data();
    view.vu0_micro = micro.data();
    view.vu0_data = data.data();
  }
  void install(const ir::Module &m) {
    std::memcpy(ram.data() + 0x1000, m.image.bytes.data(),
                m.image.bytes.size());
  }
};
std::uint32_t read(ReEmotionMemoryViewV1 *view, std::uint32_t reg,
                   std::uint32_t interlock, std::uint32_t *out) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.reads;
  d.reg = reg;
  d.interlock = interlock;
  if (!d.status)
    *out = reg == 27 ? d.cmsar0 : 0x80000001;
  return d.status;
}
std::uint32_t write(ReEmotionMemoryViewV1 *view, std::uint32_t reg,
                    std::uint32_t interlock, std::uint32_t value) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.writes;
  d.reg = reg;
  d.interlock = interlock;
  d.value = value;
  if (!d.status && reg == 27)
    d.cmsar0 = value & 0xffff;
  return d.status;
}
std::uint32_t start(ReEmotionMemoryViewV1 *view, std::uint32_t pc,
                    ReEmotionVuReplyV1 *reply) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.starts;
  if (d.starts == 1)
    d.first_pc = pc;
  d.pc = pc;
  *reply = {2, pc + 16, 0};
  return d.start_status ? d.start_status : d.status;
}
std::uint32_t macro(ReEmotionMemoryViewV1 *view, std::uint32_t opcode,
                    std::uint32_t destination, std::uint32_t source,
                    std::uint32_t target, std::uint32_t mask) {
  auto &d = *reinterpret_cast<Device *>(view);
  d.macros.push_back({opcode, destination, source, target, mask});
  return d.status;
}
constexpr ReEmotionB128 high = ReEmotionB128(UINT64_C(0xfedcba9876543210))
                               << 64;
std::uint32_t vector_read(ReEmotionMemoryViewV1 *view, std::uint32_t reg,
                          std::uint32_t interlock, ReEmotionB128 *out) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.vector_reads;
  d.reg = reg;
  d.interlock = interlock;
  if (!d.status)
    *out = reg ? d.vf[reg] : ReEmotionB128(0x3f800000) << 96;
  return d.status;
}
std::uint32_t vector_write(ReEmotionMemoryViewV1 *view, std::uint32_t reg,
                           std::uint32_t interlock, std::uint64_t lo,
                           std::uint64_t hi) {
  auto &d = *reinterpret_cast<Device *>(view);
  ++d.vector_writes;
  d.reg = reg;
  d.interlock = interlock;
  if (!d.status && reg)
    d.vf[reg] = (ReEmotionB128(hi) << 64) | lo;
  return d.status;
}
std::uint32_t memory_read(ReEmotionMemoryViewV1 *view, std::uint64_t address,
                          std::uint32_t width, ReEmotionB128 *out) {
  auto &d = *reinterpret_cast<Device *>(view);
  CHECK(address == 0x1000f500);
  CHECK(width == 16);
  ++d.memory_reads;
  if (!d.memory_status)
    *out = d.memory_value;
  return d.memory_status;
}
std::uint32_t memory_write(ReEmotionMemoryViewV1 *view, std::uint64_t address,
                           std::uint32_t width, std::uint64_t lo,
                           std::uint64_t hi) {
  auto &d = *reinterpret_cast<Device *>(view);
  CHECK(address == 0x1000f500);
  CHECK(width == 16);
  ++d.memory_writes;
  if (!d.memory_status)
    d.memory_value = (ReEmotionB128(hi) << 64) | lo;
  return d.memory_status;
}
ReEmotionEeContextV1 context() {
  ReEmotionEeContextV1 c{};
  c.layout_id = REEMOTION_EE_CONTEXT_LAYOUT;
  c.struct_bytes = REEMOTION_EE_CONTEXT_BYTES;
  c.pc = 0x1000;
  c.state_features = 7;
  c.gpr[2] = high | 2;
  c.gpr[4] = high | UINT64_C(0x1122334480000001);
  c.gpr[5] = 0x11004000;
  c.gpr[0] = 99;
  return c;
}
void interpret(
    const ir::Module &m, Device &d, ReEmotionEeContextV1 &c,
    std::uint32_t reason,
    interpreter::Fault fault = interpreter::Fault::coprocessor_unusable) {
  auto program = interpreter::prepare(m);
  REQUIRE(program);
  interpreter::Environment e;
  e.memory = &d.view;
  e.vu0 = {start, read, write, vector_read, vector_write, macro};
  e.mmio = {memory_read, memory_write, test_clock_v2};
  auto outcome = interpreter::execute(*program, c, e, {100});
  REQUIRE(outcome);
  CHECK(static_cast<unsigned>(outcome->reason) == reason);
  if (reason == 2) {
    CHECK(outcome->fault == fault);
    if (fault == interpreter::Fault::coprocessor_unusable)
      CHECK(outcome->detail_code == 2);
  }
}
#ifdef REEMOTION_TEST_NATIVE_SERIAL
std::vector<std::byte> package(const ir::Module &m, aot::LlvmOptimization opt) {
  auto object = reemotion::test::compile_object(m, {opt});
  REQUIRE_MESSAGE(object, (object ? "" : object.error().message));
  auto linked = aot::link_single_object(*object);
  REQUIRE(linked);
  return std::move(*linked);
}
void native(std::span<const std::byte> bytes, Device &d,
            ReEmotionEeContextV1 &c, unsigned reason) {
  auto loaded = runtime::load_host_package(
      bytes, {memory_read, memory_write, test_clock_v2}, {},
      {start, read, write, vector_read, vector_write, macro});
  REQUIRE_MESSAGE(loaded, (loaded ? "" : loaded.error().message));
  REQUIRE(loaded->entry());
  CHECK(invoke_entry(loaded->entry(), &d.view, &c) == reason);
}
#endif
} // namespace
TEST_CASE("EE macros transport typed operands without touching CPU registers") {
  auto m = module({0x4be208ec, 0x4a0208f0, 0x4b441b7d, 0x4b2533ff, 0x10420002,
                   0x4be208ec, 0x24060055, 0x24070066});
  const std::vector<std::array<std::uint32_t, 5>> expected{{1, 3, 1, 2, 15},
                                                           {2, 3, 1, 2, 0},
                                                           {3, 3, 4, 0, 10},
                                                           {4, 5, 6, 0, 9},
                                                           {1, 3, 1, 2, 15}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    const auto source = c.gpr[4];
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[4] == source);
    CHECK(c.gpr[3] == 0);
    CHECK(c.gpr[6] == 0);
    CHECK(c.gpr[7] == 0x66);
    CHECK(c.pc == 0x1020);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}
TEST_CASE("Every broadcast macro passes its scalar selection with O3") {
  auto m =
      module({0x4be208c0u, 0x4be208c1u, 0x4be208c2u, 0x4be208c3u, 0x4be208c4u,
              0x4be208c5u, 0x4be208c6u, 0x4be208c7u, 0x4be208c8u, 0x4be208c9u,
              0x4be208cau, 0x4be208cbu, 0x4be208ccu, 0x4be208cdu, 0x4be208ceu,
              0x4be208cfu, 0x4be208d0u, 0x4be208d1u, 0x4be208d2u, 0x4be208d3u,
              0x4be208d4u, 0x4be208d5u, 0x4be208d6u, 0x4be208d7u, 0x4be208d8u,
              0x4be208d9u, 0x4be208dau, 0x4be208dbu, 0x4be2083cu, 0x4be2083du,
              0x4be2083eu, 0x4be2083fu, 0x4be2087cu, 0x4be2087du, 0x4be2087eu,
              0x4be2087fu, 0x4be208bcu, 0x4be208bdu, 0x4be208beu, 0x4be208bfu,
              0x4be208fcu, 0x4be208fdu, 0x4be208feu, 0x4be208ffu, 0x4be209bcu,
              0x4be209bdu, 0x4be209beu, 0x4be209bfu});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {261, 3, 1, 2, 15},  {517, 3, 1, 2, 15},  {773, 3, 1, 2, 15},
      {1029, 3, 1, 2, 15}, {257, 3, 1, 2, 15},  {513, 3, 1, 2, 15},
      {769, 3, 1, 2, 15},  {1025, 3, 1, 2, 15}, {268, 3, 1, 2, 15},
      {524, 3, 1, 2, 15},  {780, 3, 1, 2, 15},  {1036, 3, 1, 2, 15},
      {269, 3, 1, 2, 15},  {525, 3, 1, 2, 15},  {781, 3, 1, 2, 15},
      {1037, 3, 1, 2, 15}, {263, 3, 1, 2, 15},  {519, 3, 1, 2, 15},
      {775, 3, 1, 2, 15},  {1031, 3, 1, 2, 15}, {264, 3, 1, 2, 15},
      {520, 3, 1, 2, 15},  {776, 3, 1, 2, 15},  {1032, 3, 1, 2, 15},
      {262, 3, 1, 2, 15},  {518, 3, 1, 2, 15},  {774, 3, 1, 2, 15},
      {1030, 3, 1, 2, 15}, {270, 0, 1, 2, 15},  {526, 0, 1, 2, 15},
      {782, 0, 1, 2, 15},  {1038, 0, 1, 2, 15}, {271, 0, 1, 2, 15},
      {527, 0, 1, 2, 15},  {783, 0, 1, 2, 15},  {1039, 0, 1, 2, 15},
      {273, 0, 1, 2, 15},  {529, 0, 1, 2, 15},  {785, 0, 1, 2, 15},
      {1041, 0, 1, 2, 15}, {274, 0, 1, 2, 15},  {530, 0, 1, 2, 15},
      {786, 0, 1, 2, 15},  {1042, 0, 1, 2, 15}, {272, 0, 1, 2, 15},
      {528, 0, 1, 2, 15},  {784, 0, 1, 2, 15},  {1040, 0, 1, 2, 15}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    const auto before = c.gpr[4];
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[4] == before);
    CHECK(c.pc == 0x10c0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}

TEST_CASE("I/Q macros transport scalar selectors without a fake VF source") {
  auto m =
      module({0x4be008dcu, 0x4be008ddu, 0x4be008deu, 0x4be008dfu, 0x4be008e0u,
              0x4be008e1u, 0x4be008e2u, 0x4be008e3u, 0x4be008e4u, 0x4be008e5u,
              0x4be008e6u, 0x4be008e7u, 0x4be009fcu, 0x4be009feu, 0x4be00a3cu,
              0x4be00a3du, 0x4be00a3eu, 0x4be00a3fu, 0x4be00a7cu, 0x4be00a7du,
              0x4be00a7eu, 0x4be00a7fu});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {1542, 3, 1, 0, 15}, {1287, 3, 1, 0, 15}, {1286, 3, 1, 0, 15},
      {1288, 3, 1, 0, 15}, {1541, 3, 1, 0, 15}, {1548, 3, 1, 0, 15},
      {1285, 3, 1, 0, 15}, {1292, 3, 1, 0, 15}, {1537, 3, 1, 0, 15},
      {1549, 3, 1, 0, 15}, {1281, 3, 1, 0, 15}, {1293, 3, 1, 0, 15},
      {1552, 0, 1, 0, 15}, {1296, 0, 1, 0, 15}, {1550, 0, 1, 0, 15},
      {1553, 0, 1, 0, 15}, {1294, 0, 1, 0, 15}, {1297, 0, 1, 0, 15},
      {1551, 0, 1, 0, 15}, {1554, 0, 1, 0, 15}, {1295, 0, 1, 0, 15},
      {1298, 0, 1, 0, 15},
  };
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    const auto before = c.gpr[4];
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[4] == before);
    CHECK(c.pc == 0x1058);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}

TEST_CASE("Q macros transport typed lanes including an EE delay slot") {
  auto m = module({0x4a820bbc, 0x4b0203bd, 0x4a620bbe, 0x10420002, 0x4a0003bf,
                   0x24060055, 0x24070066});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {19, 0, 1, 2, 1}, {20, 0, 0, 2, 2}, {21, 3, 1, 2, 0}, {22, 0, 0, 0, 0}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[4] == (high | UINT64_C(0x1122334480000001)));
    CHECK(c.gpr[6] == 0);
    CHECK(c.gpr[7] == 0x66);
    CHECK(c.pc == 0x101c);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}

TEST_CASE("Unary outer-product and NOP macros transport canonical operands") {
  auto m = module({0x4be209fd, 0x4be2097c, 0x4be2097d, 0x4be2097e, 0x4be2097f,
                   0x4be2093c, 0x4be2093d, 0x4be2093e, 0x4be2093f, 0x4be20b3c,
                   0x4be20b3d, 0x4bc20afe, 0x4bc208ee, 0x10420002, 0x4a0002ff,
                   0x24060055, 0x24070066});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {23, 2, 1, 0, 15},  {24, 2, 1, 0, 15},  {24, 2, 1, 4, 15},
      {24, 2, 1, 12, 15}, {24, 2, 1, 15, 15}, {25, 2, 1, 0, 15},
      {25, 2, 1, 4, 15},  {25, 2, 1, 12, 15}, {25, 2, 1, 15, 15},
      {26, 2, 1, 0, 15},  {27, 2, 1, 0, 15},  {28, 0, 1, 2, 14},
      {29, 3, 1, 2, 14},  {30, 0, 0, 0, 0}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[4] == (high | UINT64_C(0x1122334480000001)));
    CHECK(c.gpr[6] == 0);
    CHECK(c.gpr[7] == 0x66);
    CHECK(c.pc == 0x1044);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}

TEST_CASE(
    "Integer memory random and clipping macros transport canonical operands") {
  auto m = module({0x4a020c32, 0x4be20bfd, 0x4a420bfc, 0x4be20b7c, 0x4be20b7e,
                   0x4be20b7f, 0x4b020bfe, 0x4be2043d, 0x4be2043c, 0x4a600c3e,
                   0x4a200c3f, 0x10420002, 0x4bc209ff, 0x24060055, 0x24070066});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {31, 2, 1, 16, 0}, {32, 2, 1, 0, 15}, {33, 2, 1, 0, 2},
      {34, 2, 1, 0, 15}, {35, 2, 1, 0, 15}, {36, 1, 2, 0, 15},
      {37, 2, 1, 0, 8},  {38, 2, 0, 0, 15}, {39, 2, 0, 0, 15},
      {40, 0, 1, 0, 3},  {41, 0, 1, 0, 1},  {42, 0, 1, 2, 14}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.pc == 0x103c);
    CHECK(c.gpr[6] == 0);
    CHECK(c.gpr[7] == 0x66);
    CHECK(c.gpr[4] == (high | UINT64_C(0x1122334480000001)));
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}

TEST_CASE("Macro fixture B64 integer setup wraps and preserves high halves") {
  // DADDIU r4,r4,-1; DSLL r4,r4,31; DADDIU r0,r4,1.
  auto m = module({0x6484ffff, 0x000427f8, 0x64800001});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.gpr[4] = high;
    interpret(m, d, c, 1);
    CHECK(c.gpr[4] == (high | UINT64_C(0xffffffff80000000)));
    CHECK(c.gpr[0] == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.gpr[4] = high;
    native(binary, n, nc, 1);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}
TEST_CASE("Additional EE macros use the same typed transport in every mode") {
  auto m = module({0x4be208e8, 0x4be208ea, 0x4be208eb, 0x4be208ef, 0x4a0208f1,
                   0x4a0208f4, 0x4a0208f5, 0x10420002, 0x4b4208e8, 0x24060055,
                   0x24070066});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {5, 3, 1, 2, 15}, {6, 3, 1, 2, 15}, {7, 3, 1, 2, 15}, {8, 3, 1, 2, 15},
      {9, 3, 1, 2, 0},  {10, 3, 1, 2, 0}, {11, 3, 1, 2, 0}, {5, 3, 1, 2, 10}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[3] == 0);
    CHECK(c.gpr[4] == (high | UINT64_C(0x1122334480000001)));
    CHECK(c.gpr[6] == 0);
    CHECK(c.gpr[7] == 0x66);
    CHECK(c.pc == 0x102c);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}
TEST_CASE(
    "EE macro failure keeps captured slots and COP2 gates prevent calls") {
  for (auto word :
       {0x4be208ecu, 0x4a0208f0u, 0x4b441b7du, 0x4b2533ffu, 0x4be208e8u,
        0x4be208eau, 0x4be208ebu, 0x4be208efu, 0x4a0208f1u, 0x4a0208f4u,
        0x4a0208f5u, 0x4be208e9u, 0x4be208edu, 0x4be20abcu, 0x4be20afcu,
        0x4be20abeu, 0x4be20abdu, 0x4be20afdu, 0x4be208c0u, 0x4be208c7u,
        0x4be208cau, 0x4be208cdu, 0x4be208d0u, 0x4be208d5u, 0x4be208dau,
        0x4be2083fu, 0x4be2087cu, 0x4be208bdu, 0x4be208feu, 0x4be209bfu,
        0x4be008dcu, 0x4be008ddu, 0x4be008deu, 0x4be008dfu, 0x4be008e0u,
        0x4be008e1u, 0x4be008e2u, 0x4be008e3u, 0x4be008e4u, 0x4be008e5u,
        0x4be008e6u, 0x4be008e7u, 0x4be009fcu, 0x4be009feu, 0x4be00a3cu,
        0x4be00a3du, 0x4be00a3eu, 0x4be00a3fu, 0x4be00a7cu, 0x4be00a7du,
        0x4be00a7eu, 0x4be00a7fu, 0x4a820bbcu, 0x4b0203bdu, 0x4a620bbeu,
        0x4a0003bfu, 0x4be209fdu, 0x4be2097cu, 0x4be2097du, 0x4be2097eu,
        0x4be2097fu, 0x4be2093cu, 0x4be2093du, 0x4be2093eu, 0x4be2093fu,
        0x4be20b3cu, 0x4be20b3du, 0x4bc20afeu, 0x4bc208eeu, 0x4a0002ffu,
        0x4a020c32u, 0x4be20bfdu, 0x4a420bfcu, 0x4be20b7cu, 0x4be20b7eu,
        0x4be20b7fu, 0x4b020bfeu, 0x4be2043du, 0x4be2043cu, 0x4a600c3eu,
        0x4a200c3fu, 0x4bc209ffu}) {
    auto m = module({0x10420002, word, 0x24060055, 0x24070066});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    {
      const auto mode = aot::LlvmOptimization::o3;
      auto binary = package(m, mode);
#endif
      for (auto status : {3u, 4u, 99u}) {
        Device d;
        d.install(m);
        d.status = status;
        auto c = context();
        c.state_features |=
            REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
        interpret(m, d, c, status == 3 ? 3 : 4);
        CHECK(d.macros.size() == 1);
        CHECK(c.pc == 0x1004);
        CHECK(c.branch_pc == 0x1000);
        CHECK(c.captured_target == 0x100c);
        CHECK(c.control_flags == 3);
        CHECK(c.gpr[7] == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
        Device n;
        n.status = status;
        auto nc = context();
        nc.state_features = c.state_features;
        native(binary, n, nc, status == 3 ? 3 : 4);
        CHECK(n.macros == d.macros);
        CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
#endif
      }
      for (auto access : {UINT64_C(0), REEMOTION_EE_COP2_ACCESS_BOUND}) {
        Device d;
        d.install(m);
        auto c = context();
        c.state_features |= access;
        interpret(m, d, c, access ? 2 : 3);
        CHECK(d.macros.empty());
#ifdef REEMOTION_TEST_NATIVE_SERIAL
        Device n;
        auto nc = context();
        nc.state_features = c.state_features;
        native(binary, n, nc, access ? 2 : 3);
        CHECK(n.macros.empty());
#endif
      }
#ifdef REEMOTION_TEST_NATIVE_SERIAL
      auto missing = runtime::load_host_package(
          binary, {memory_read, memory_write, test_clock_v2}, {},
          {start, read, write, vector_read, vector_write});
      REQUIRE_FALSE(missing);
      CHECK(missing.error().kind == runtime::LoadErrorKind::binding);
      CHECK(missing.error().message.find("macro_v1") != std::string::npos);
    }
#endif
    Device d;
    d.install(m);
    auto p = interpreter::prepare(m);
    REQUIRE(p);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpreter::Environment e;
    e.memory = &d.view;
    auto missing = interpreter::execute(*p, c, e);
    REQUIRE(missing);
    CHECK(missing->reason == interpreter::ExitReason::unsupported);
    CHECK(d.macros.empty());
    CHECK(c.pc == 0x1004);
  }
}
TEST_CASE("ACC macros pass implicit destinations through every EE engine") {
  auto m = module({0x4be208e9, 0x4be208ed, 0x4be20abc, 0x4be20afc, 0x4be20abe,
                   0x4be20abd, 0x4be20afd, 0x10420002, 0x4b220abc, 0x24060055,
                   0x24070066});
  const std::vector<std::array<std::uint32_t, 5>> expected{
      {12, 3, 1, 2, 15}, {13, 3, 1, 2, 15}, {14, 0, 1, 2, 15},
      {15, 0, 1, 2, 15}, {16, 0, 1, 2, 15}, {17, 0, 1, 2, 15},
      {18, 0, 1, 2, 15}, {14, 0, 1, 2, 9}};
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpret(m, d, c, 1);
    CHECK(d.macros == expected);
    CHECK(c.gpr[4] == (high | UINT64_C(0x1122334480000001)));
    CHECK(c.gpr[6] == 0);
    CHECK(c.gpr[7] == 0x66);
    CHECK(c.pc == 0x102c);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    auto nc = context();
    nc.state_features = c.state_features;
    native(binary, n, nc, 1);
    CHECK(n.macros == expected);
    CHECK(std::memcmp(&nc, &c, sizeof(c)) == 0);
  }
#endif
}
TEST_CASE("EE VF transfers replace all128 bits including captured slots and "
          "zero registers") {
  // QMTC2.I VF31 <-r4; branch captures equality before QMFC2.I changes r2.
  auto m = module({0x48a4f801, 0x10420002, 0x4822f801, 0x24060055, 0x4820f800,
                   0x48a00001, 0x48230000, 0x48a01800, 0x48241801});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    Device d;
    d.install(m);
    auto ir = context();
    ir.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    const auto input = ir.gpr[4];
    auto c = ir;
    interpret(m, d, ir, 1);
    CHECK(ir.gpr[2] == input);
    CHECK(ir.gpr[3] == (ReEmotionB128(0x3f800000) << 96));
    CHECK(ir.gpr[4] == 0);
    CHECK(ir.gpr[0] == 0);
    CHECK(ir.gpr[6] == 0);
    CHECK(d.vf[31] == input);
    CHECK(d.vf[3] == 0);
    CHECK(d.vector_reads == 4);
    CHECK(d.vector_writes == 3);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device n;
    n.install(m);
    native(binary, n, c, 1);
    CHECK(std::memcmp(&c, &ir, sizeof c) == 0);
    CHECK(n.vf == d.vf);
    CHECK(n.vector_reads == d.vector_reads);
    CHECK(n.vector_writes == d.vector_writes);
  }
#endif
}

TEST_CASE("LQC2 and SQC2 retain raw halves alignment alias and VF00 memory "
          "accesses") {
  // Load VF1; store same value; load VF00 (access still occurs); store
  // constant.
  auto m = module({0xd8a10000, 0xf8a10010, 0xd8a00000, 0xf8a00020});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    for (std::uint64_t address :
         {UINT64_C(0x11004000), UINT64_C(0x91004000),
          UINT64_C(0xffffffffb1004000), UINT64_C(0x11004001),
          UINT64_C(0x0000000191004000)}) {
      Device d;
      d.install(m);
      const ReEmotionB128 raw = high | UINT64_C(0xff80000100000001);
      std::memcpy(d.data.data(), &raw, 16);
      auto ir = context();
      ir.gpr[5] = address;
      ir.state_features |=
          REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
      auto c = ir;
      const bool valid = address == 0x11004000 || address == 0x91004000 ||
                         address == UINT64_C(0xffffffffb1004000);
      interpret(m, d, ir, valid ? 1 : 2, interpreter::Fault::address_load);
      if (valid) {
        CHECK(d.vf[1] == raw);
        ReEmotionB128 stored;
        std::memcpy(&stored, d.data.data() + 16, 16);
        CHECK(stored == raw);
        std::memcpy(&stored, d.data.data() + 32, 16);
        CHECK(stored == (ReEmotionB128(0x3f800000) << 96));
        CHECK(d.vector_reads == 2);
        CHECK(d.vector_writes == 2);
      } else {
        CHECK(ir.pc == 0x1000);
        CHECK(d.vector_reads == 0);
        CHECK(d.vector_writes == 0);
      }
#ifdef REEMOTION_TEST_NATIVE_SERIAL
      Device n;
      n.install(m);
      std::memcpy(n.data.data(), &raw, 16);
      native(binary, n, c, valid ? 1 : 2);
      CHECK(std::memcmp(&c, &ir, sizeof c) == 0);
      CHECK(n.vf == d.vf);
      CHECK(n.data == d.data);
      CHECK(n.vector_reads == d.vector_reads);
      CHECK(n.vector_writes == d.vector_writes);
#endif
    }
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  }
#endif
}

TEST_CASE(
    "A post-read LQC2 failure is terminal and cannot replay an MMIO effect") {
  auto m = module({0x10420002, 0xd8a10000, 0x24060055, 0x24070077});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    for (unsigned status : {1u, 2u, 3u, 4u, 99u}) {
      Device d;
      d.install(m);
      d.status = status;
      d.memory_value = high | UINT64_C(0x0123456789abcdef);
      auto ir = context();
      ir.gpr[5] = 0x1000f500;
      ir.state_features |=
          REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
      auto c = ir;
      interpret(m, d, ir, 4);
      CHECK(d.memory_reads == 1);
      CHECK(d.vector_writes == 1);
      CHECK(d.vf[1] == 0);
      CHECK(ir.pc == 0x1004);
      CHECK(ir.branch_pc == 0x1000);
      CHECK(ir.control_flags == 3);
      CHECK(ir.captured_target == 0x100c);
      CHECK(ir.gpr[7] == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
      Device n;
      n.install(m);
      n.status = status;
      n.memory_value = d.memory_value;
      native(binary, n, c, 4);
      CHECK(std::memcmp(&c, &ir, sizeof c) == 0);
      CHECK(n.memory_reads == 1);
      CHECK(n.vector_writes == 1);
      CHECK(n.vf == d.vf);
    }
  }
#else
  }
#endif
}
TEST_CASE("EE COP2 bound disabled and unknown accesses preserve precise slot "
          "state without device calls") {
  for (auto word : {0x4842e801U, 0x48220801U, 0x48a20801U, 0xd8a10000U,
                    0xf8a10000U, 0x4a00d839U}) {
    auto m = module({0x10420002, word, 0x24060055, 0x24070077});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    {
      const auto opt = aot::LlvmOptimization::o3;
      auto binary = package(m, opt);
#endif
      for (std::uint64_t binding :
           std::array<std::uint64_t, 2>{0, REEMOTION_EE_COP2_ACCESS_BOUND}) {
        Device d;
        d.install(m);
        auto c = context();
        c.state_features |= binding;
        auto ir = c;
        interpret(m, d, ir, binding ? 2 : 3);
        CHECK(ir.pc == 0x1004);
        CHECK(ir.branch_pc == 0x1000);
        CHECK(ir.control_flags == 3);
        CHECK(ir.captured_target == 0x100c);
        CHECK(ir.gpr[2] == (high | 2));
        CHECK(d.reads == 0);
        CHECK(d.vector_reads == 0);
        CHECK(d.vector_writes == 0);
        CHECK(d.memory_reads == 0);
        CHECK(d.memory_writes == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
        native(binary, d, c, binding ? 2 : 3);
        CHECK(c.pc == ir.pc);
        CHECK(c.branch_pc == ir.branch_pc);
        CHECK(c.control_flags == ir.control_flags);
        CHECK(c.captured_target == ir.captured_target);
#endif
      }
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    }
#endif
  }
}
TEST_CASE(
    "EE vector transport failure leaves the current transfer uncommitted") {
  for (auto word : {0x48220801U, 0x48a20801U, 0xf8a10000U}) {
    auto m = module({word, 0x24070077});
    auto wire = ir::serialize_module(m);
    REQUIRE(wire);
    auto restored = ir::parse_module(*wire);
    REQUIRE(restored);
    auto repeated = ir::serialize_module(*restored);
    REQUIRE(repeated);
    CHECK(*wire == *repeated);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    auto binary = package(*restored, aot::LlvmOptimization::o3);
#endif
    for (auto status : {1U, 2U, 3U, 4U, 99U}) {
      Device d;
      d.install(m);
      d.status = status;
      d.vf[1] = high | 99;
      auto c = context();
      c.state_features |=
          REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
      auto ir = c;
      const auto reason = status == 3 ? 3 : 4;
      interpret(m, d, ir, reason);
      CHECK(ir.pc == 0x1000);
      CHECK(ir.gpr[2] == c.gpr[2]);
      CHECK(ir.gpr[7] == 0);
      CHECK(d.vf[1] == (high | 99));
      CHECK(d.memory_writes == 0);
      CHECK(d.vector_reads + d.vector_writes == 1);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
      Device f;
      f.install(m);
      f.status = status;
      f.vf[1] = high | 99;
      native(binary, f, c, reason);
      CHECK(std::memcmp(&c, &ir, sizeof(c)) == 0);
      CHECK(f.vf == d.vf);
      CHECK(f.data == d.data);
      CHECK(f.vector_reads + f.vector_writes == 1);
#endif
    }
  }
}
TEST_CASE("EE vector memory failure cannot commit a load or a store") {
  for (auto word : {0xd8a10000U, 0xf8a10000U}) {
    auto m = module({word, 0x24070077});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    auto binary = package(m, aot::LlvmOptimization::o3);
#endif
    Device d;
    d.install(m);
    d.memory_status = 3;
    d.memory_value = high | 123;
    d.vf[1] = high | 99;
    auto c = context();
    c.gpr[5] = 0x1000f500;
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    auto ir = c;
    interpret(m, d, ir, 3);
    CHECK(ir.pc == 0x1000);
    CHECK(ir.gpr[7] == 0);
    CHECK(d.vf[1] == (high | 99));
    CHECK(d.memory_value == (high | 123));
    CHECK(d.vector_writes == 0);
    CHECK(d.memory_reads + d.memory_writes == 1);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device f;
    f.install(m);
    f.memory_status = 3;
    f.memory_value = high | 123;
    f.vf[1] = high | 99;
    native(binary, f, c, 3);
    CHECK(std::memcmp(&c, &ir, sizeof(c)) == 0);
    CHECK(f.memory_value == d.memory_value);
    CHECK(f.vf == d.vf);
    CHECK(f.vector_writes == 0);
    CHECK(f.memory_reads + f.memory_writes == 1);
#endif
  }
}
TEST_CASE("EE COP2 scalar transport sign extends read preserves high half "
          "invokes r0 and continues without context reload") {
  auto m = module({0x10420002, 0x4842e801, 0x24060055, 0x4840e800, 0x48c4e001,
                   0x4a000078, 0x4a000078});
  auto initialized = context();
  initialized.state_features |=
      REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
  Device d;
  d.install(m);
  auto ir = initialized;
  interpret(m, d, ir, 1);
  CHECK(ir.gpr[2] == (high | UINT64_C(0xffffffff80000001)));
  CHECK(ir.gpr[0] == 0);
  CHECK(ir.gpr[6] == 0);
  CHECK(d.reads == 2);
  CHECK(d.writes == 1);
  CHECK(d.value == 0x80000001);
  CHECK(d.reg == 28);
  CHECK(d.interlock == 1);
  CHECK(d.starts == 2);
  CHECK(d.pc == 8);
  CHECK(ir.pc == 0x101c);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto opt = aot::LlvmOptimization::o3;
    auto binary = package(m, opt);
    Device f;
    f.install(m);
    auto c = initialized;
    native(binary, f, c, 1);
    for (unsigned i = 0; i < 32; ++i)
      CHECK(c.gpr[i] == ir.gpr[i]);
    CHECK(c.pc == ir.pc);
    CHECK(f.reads == 2);
    CHECK(f.writes == 1);
    CHECK(f.value == 0x80000001);
    CHECK(f.interlock == 1);
    CHECK(f.starts == 2);
    CHECK(f.pc == 8);
  }
#endif
}
TEST_CASE("VCALLMSR reads device CMSAR0 and captures ordinary and slot "
          "continuations") {
  // Source low16=1; the second start observes a new CCR27=0, not an EE GPR.
  auto m = module(
      {0x48c4d800, 0x10420002, 0x4a00d839, 0x24060055, 0x48c0d801, 0x4a00d839});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#else
  {
#endif
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    auto ir = c;
    interpret(m, d, ir, 1);
    CHECK(d.reads == 2);
    CHECK(d.starts == 2);
    CHECK(d.first_pc == 8);
    CHECK(d.pc == 0);
    CHECK(ir.gpr[6] == 0);
    CHECK(ir.gpr[4] == c.gpr[4]);
    CHECK(ir.pc == 0x1018);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
    Device f;
    f.install(m);
    native(binary, f, c, 1);
    CHECK(std::memcmp(&c, &ir, sizeof c) == 0);
    CHECK(f.reads == d.reads);
    CHECK(f.starts == d.starts);
    CHECK(f.first_pc == 8);
    CHECK(f.pc == 0);
#endif
  }
}
TEST_CASE(
    "VCALLMSR rejected reads bad addresses and failed starts never replay") {
  auto m = module({0x10420002, 0x4a00d839, 0x24060055, 0x24070077});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto mode = aot::LlvmOptimization::o3;
    auto binary = package(m, mode);
#endif
    for (auto [index, read_status, start_status] :
         {std::array{1u, 3u, 0u}, std::array{1u, 99u, 0u},
          std::array{512u, 0u, 0u}, std::array{0x80000001u, 0u, 0u},
          std::array{511u, 0u, 3u}, std::array{511u, 0u, 4u}}) {
      Device d;
      d.install(m);
      d.cmsar0 = index;
      d.status = read_status;
      d.start_status = start_status;
      auto c = context();
      c.state_features |=
          REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
      auto ir = c;
      const auto reason = read_status == 99 || start_status == 4 ? 4 : 3;
      interpret(m, d, ir, reason);
      CHECK(ir.pc == 0x1004);
      CHECK(ir.branch_pc == 0x1000);
      CHECK(ir.captured_target == 0x100c);
      CHECK(ir.control_flags == 3);
      CHECK(ir.gpr[7] == 0);
      CHECK(d.reads == 1);
      CHECK(d.starts == (start_status ? 1 : 0));
#ifdef REEMOTION_TEST_NATIVE_SERIAL
      Device f;
      f.install(m);
      f.cmsar0 = index;
      f.status = read_status;
      f.start_status = start_status;
      native(binary, f, c, reason);
      CHECK(std::memcmp(&c, &ir, sizeof c) == 0);
      CHECK(f.reads == d.reads);
      CHECK(f.starts == d.starts);
      if (f.starts)
        CHECK(f.pc == 4088);
#endif
    }
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  }
#endif
}
TEST_CASE("VCALLMSR requires both providers before reading device state") {
  auto m = module({0x4a00d839});
  auto program = interpreter::prepare(m);
  REQUIRE(program);
  for (bool missing_read : {false, true}) {
    Device d;
    d.install(m);
    auto c = context();
    c.state_features |=
        REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
    interpreter::Environment e;
    e.memory = &d.view;
    e.vu0 = {start, read, write};
    if (missing_read)
      e.vu0.read = nullptr;
    else
      e.vu0.start = nullptr;
    auto outcome = interpreter::execute(*program, c, e);
    REQUIRE(outcome);
    CHECK(outcome->reason == interpreter::ExitReason::unsupported);
    CHECK(outcome->retired == 0);
    CHECK(c.pc == 0x1000);
    CHECK(d.reads == 0);
    CHECK(d.starts == 0);
  }
}
TEST_CASE("EE VU0 failed slot publishes captured target without continuing or "
          "repeating calls") {
  auto m = module({0x10420002, 0x4a000038, 0x24060055, 0x24070077});
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto opt = aot::LlvmOptimization::o3;
    auto binary = package(m, opt);
#endif
    for (auto status : {3U, 4U, 99U}) {
      Device d;
      d.install(m);
      d.status = status;
      auto c = context();
      c.state_features |=
          REEMOTION_EE_COP2_ACCESS_BOUND | REEMOTION_EE_COP2_ACCESS_ENABLED;
      auto ir = c;
      interpret(m, d, ir, status == 3 ? 3 : 4);
      CHECK(d.starts == 1);
      CHECK(ir.pc == 0x1004);
      CHECK(ir.control_flags == 3);
      CHECK(ir.captured_target == 0x100c);
      CHECK(ir.gpr[7] == 0);
#ifdef REEMOTION_TEST_NATIVE_SERIAL
      Device f;
      f.install(m);
      f.status = status;
      native(binary, f, c, status == 3 ? 3 : 4);
      CHECK(f.starts == 1);
      CHECK(c.pc == ir.pc);
      CHECK(c.captured_target == ir.captured_target);
      CHECK(c.control_flags == 3);
      CHECK(c.gpr[7] == 0);
#endif
    }
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  }
#endif
}
TEST_CASE("New EE integer lowering preserves width rules and direct VU data "
          "accesses") {
  // addu/subu/xor/sltu/srl/dsll32/dsrl32/sw/sd/ld/sync.l.
  auto m = module({0x00441821, 0x00443023, 0x00443826, 0x0044402b, 0x00044842,
                   0x0004507c, 0x0004587e, 0xaca40000, 0xfca40008, 0xdcaC0008,
                   0x0000000f});
  Device d;
  d.install(m);
  auto ir = context();
  interpret(m, d, ir, 1);
  CHECK(static_cast<std::uint64_t>(ir.gpr[3]) == UINT64_C(0xffffffff80000003));
  CHECK(static_cast<std::uint64_t>(ir.gpr[6]) == UINT64_C(0xffffffff80000001));
  CHECK(static_cast<std::uint64_t>(ir.gpr[7]) == UINT64_C(0x1122334480000003));
  CHECK(ir.gpr[8] == 1);
  CHECK(ir.gpr[9] == 0x40000000);
  CHECK(ir.gpr[10] == UINT64_C(0x0000000200000000));
  CHECK(ir.gpr[11] == 0x089119a2);
  CHECK(ir.gpr[12] == UINT64_C(0x1122334480000001));
#ifdef REEMOTION_TEST_NATIVE_SERIAL
  {
    const auto opt = aot::LlvmOptimization::o3;
    auto binary = package(m, opt);
    Device f;
    f.install(m);
    auto c = context();
    native(binary, f, c, 1);
    for (unsigned i = 0; i < 32; ++i)
      CHECK(c.gpr[i] == ir.gpr[i]);
    CHECK(f.data == d.data);
    CHECK(c.pc == ir.pc);
  }
#endif
}

TEST_CASE("EE interpreter shares VU backings for scalar and quadword widths "
          "through every alias") {
  auto m = module({0x90a20000, 0x94a30000, 0x9ca40000, 0xdca60000, 0x78a70000,
                   0xa0a20080, 0xa4a30080, 0xaca40080, 0xfca60080, 0x7ca70080});
  for (auto base : {0x11000000U, 0x91000000U, 0xb1000000U, 0x11004000U,
                    0x91004000U, 0xb1004000U}) {
    Device d;
    d.install(m);
    auto &bank = (base & 0x4000) ? d.data : d.micro;
    for (unsigned i = 0; i < 16; ++i)
      bank[i] = 0x80 + i;
    auto c = context();
    c.gpr[5] = base;
    interpret(m, d, c, 1);
    CHECK(c.gpr[2] == (high | 0x80));
    CHECK(c.gpr[3] == 0x8180);
    CHECK(c.gpr[4] == (high | 0x83828180));
    CHECK(c.gpr[6] == UINT64_C(0x8786858483828180));
    CHECK(static_cast<uint64_t>(c.gpr[7]) == UINT64_C(0x8786858483828180));
    CHECK(static_cast<uint64_t>(c.gpr[7] >> 64) ==
          UINT64_C(0x8f8e8d8c8b8a8988));
    CHECK(std::memcmp(bank.data(), bank.data() + 128, 16) == 0);
  }
}
