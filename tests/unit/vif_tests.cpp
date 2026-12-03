#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/ee_ipu.hpp"
#include "reemotion/runtime/ee_vif.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#include <vector>

using namespace reemotion::runtime;
namespace reemotion::runtime {
struct EeIpuTestAccess {
  static const auto &matrix(const EeIpu &s, unsigned i) {
    return s.matrices_[i];
  }
  static const auto &clut(const EeIpu &s) { return s.clut_; }
  static const auto &thresholds(const EeIpu &s) { return s.thresholds_; }
};
} // namespace reemotion::runtime

TEST_CASE("IPU SDK initialization loads real tables and resets control") {
  EeIpu ipu;
  auto read = [&](unsigned a) {
    unsigned __int128 value = 0xdeadbeef;
    REQUIRE(ipu.read(a, 4, value) == 0);
    return std::uint32_t(value);
  };
  REQUIRE(ipu.write(0x10002010, 4, 0x40000000, 0) == 0);
  CHECK(read(0x10002010) == 0);
  CHECK(ipu.take_interrupt());
  CHECK_FALSE(ipu.take_interrupt());
  REQUIRE(ipu.write(0x10002000, 4, 0, 0) == 0);
  for (unsigned matrix = 0; matrix < 2; ++matrix) {
    // Issue before input: BUSY must persist until all64 actual bytes arrive.
    REQUIRE(ipu.write(0x10002000, 4, 0x50000000 | matrix << 27, 0) == 0);
    CHECK(read(0x10002010) == 0x80000000);
    for (unsigned q = 0; q < 4; ++q) {
      std::uint64_t lo{}, hi{};
      for (unsigned b = 0; b < 8; ++b) {
        lo |= std::uint64_t(q * 16 + b + matrix) << (8 * b);
        hi |= std::uint64_t(q * 16 + b + 8 + matrix) << (8 * b);
      }
      REQUIRE(ipu.write(0x10007010, 16, lo, hi) == 0);
      CHECK(bool(read(0x10002010) & 0x80000000) == (q != 3));
    }
    for (unsigned i = 0; i < 64; ++i)
      CHECK(EeIpuTestAccess::matrix(ipu, matrix)[i] == i + matrix);
  }
  for (unsigned q = 0; q < 2; ++q)
    REQUIRE(ipu.write(0x10007010, 16, 0x0123456789abcdef, 0x1032547698badcfe) ==
            0);
  REQUIRE(ipu.write(0x10002000, 4, 0x60000000, 0) == 0);
  CHECK(read(0x10002010) == 0);
  CHECK(EeIpuTestAccess::clut(ipu)[0] ==
        0xcdef); // Raw little-endian VQ entries.
  REQUIRE(ipu.write(0x10002000, 4, 0x912301ff, 0) == 0);
  CHECK(EeIpuTestAccess::thresholds(ipu) ==
        std::array<std::uint16_t, 2>{511, 291});
  REQUIRE(ipu.write(0x10002010, 4, 0xffffffff, 0) == 0);
  CHECK(read(0x10002010) == 0x07f10000);
  CHECK(EeIpuTestAccess::thresholds(ipu) == std::array<std::uint16_t, 2>{});
  CHECK(EeIpuTestAccess::matrix(ipu, 0)[63] ==
        63); // Soft reset retains tables.
  CHECK(ipu.write(0x10002000, 4, 0xa0000001, 0) == 3); // Reserved command.
  CHECK(ipu.write(0x10007010, 8, 0, 0) == 3);
}

TEST_CASE("IPU FIFO limits, bit offset and reset IRQ use the EE device bus") {
  ReEmotionMemoryViewV1 view{};
  EeIpu ipu;
  EeDevices devices(view);
  REQUIRE(devices.bind_ipu(ipu));
  REQUIRE(devices.write(0x10002010, 4, 0x40000000) == 0);
  unsigned __int128 out{};
  REQUIRE(devices.read(0x1000f000, 4, out) == 0);
  CHECK(out == 0x100);
  REQUIRE(devices.write(0x1000f000, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10002000, 4, 4) == 0);
  REQUIRE(devices.write(0x10007010, 16, 0x67452301, 0) == 0);
  REQUIRE(devices.read(0x10002030, 4, out) == 0);
  CHECK(out == 0x12345670);
  REQUIRE(devices.read(0x10002020, 4, out) == 0);
  CHECK(out == 0x10004);
  for (unsigned i = 1; i < 8; ++i)
    REQUIRE(devices.write(0x10007010, 16, i, 0) == 0);
  CHECK(devices.write(0x10007010, 16, 99, 0) == 3);
  REQUIRE(devices.write(0x10002010, 4, 0x40000000) == 0);
  REQUIRE(devices.read(0x10002020, 4, out) == 0);
  CHECK(out == 0);
}

TEST_CASE("IPU FDEC waits for real bits and peeks without consuming payload") {
  EeIpu ipu;
  REQUIRE(ipu.write(0x10002000, 4, 0x40000004, 0) == 0);
  unsigned __int128 out{};
  REQUIRE(ipu.read(0x10002010, 4, out) == 0);
  CHECK(out == 0x80000000);
  CHECK_FALSE(ipu.take_interrupt());
  REQUIRE(ipu.write(0x10007010, 16, 0x67452301, 0) == 0);
  REQUIRE(ipu.read(0x10002000, 4, out) == 0);
  CHECK(out == 0x12345670);
  REQUIRE(ipu.read(0x10002030, 4, out) == 0);
  CHECK(out == 0x12345670);
  REQUIRE(ipu.read(0x10002020, 4, out) == 0);
  CHECK(out == 0x10004);
  CHECK(ipu.take_interrupt());
  REQUIRE(ipu.write(0x10002000, 4, 0x40000000, 0) == 0);
  REQUIRE(ipu.read(0x10002000, 8, out) == 0);
  CHECK(out == 0x12345670);
  REQUIRE(ipu.write(0x10002000, 4, 0x40000004, 0) == 0);
  REQUIRE(ipu.read(0x10002000, 4, out) == 0);
  CHECK(out == 0x23456700);
}
namespace {
std::vector<std::byte> words(std::initializer_list<std::uint32_t> values) {
  std::vector<std::byte> result;
  for (auto value : values)
    for (std::uint32_t i = 0; i < 4; ++i)
      result.push_back(std::byte((value >> (8 * i)) & 255));
  return result;
}
std::uint32_t word(std::span<const std::uint8_t> bytes, std::uint32_t at = 0) {
  std::uint32_t value = 0;
  for (std::uint32_t i = 0; i < 4; ++i)
    value |= std::uint32_t(bytes[at + i]) << (8 * i);
  return value;
}
struct Fixture {
  std::array<std::uint8_t, 16384> micro{}, data{};
  EeVif vif;
  explicit Fixture(std::uint32_t unit = 0) : vif(unit) {
    const auto size = unit ? 16384u : 4096u;
    REQUIRE(
        vif.bind(std::span(micro).first(size), std::span(data).first(size)));
  }
  std::uint32_t reg(std::uint32_t at) {
    std::uint32_t result{};
    REQUIRE(vif.read(at, result) == 0);
    return result;
  }
};
} // namespace

TEST_CASE("DMAC enable latch suspends bus effects and resumes or cancels STR") {
  std::array<std::uint8_t, 4096> ram{};
  std::array<std::uint8_t, 16384> scratch{};
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = scratch.data();
  EeDevices devices(view);
  const auto reg = [&](std::uint32_t address) {
    unsigned __int128 value{};
    REQUIRE(devices.read(address, 4, value) == 0);
    return static_cast<std::uint32_t>(value);
  };
  CHECK(reg(0x1000f520) == 0);
  REQUIRE(devices.write(0x1000f590, 4, 0x11201) == 0);
  CHECK(reg(0x1000f520) == 0x11201);
  CHECK(reg(0x1000f590) == 0x11201);
  CHECK(devices.write(0x1000f520, 4, 0) == 3);
  CHECK(devices.write(0x1000f590, 2, 0) == 3);
  CHECK(reg(0x1000f520) == 0x11201);
  // Scratchpad-to-RAM DMA8 is armed while globally suspended. The source is
  // read only when the bus resumes, not at the register-write acceptance.
  REQUIRE(devices.write(0x1000d010, 4, 0x100) == 0);
  REQUIRE(devices.write(0x1000d020, 4, 1) == 0);
  REQUIRE(devices.write(0x1000d080, 4, 0) == 0);
  REQUIRE(devices.write(0x1000d000, 4, 0x100) == 0);
  scratch[0] = 0x5a;
  CHECK(ram[0x100] == 0);
  CHECK(reg(0x1000d020) == 1);
  CHECK((reg(0x1000e010) & 0x100) == 0);
  SUBCASE("resume completes actual copy once") {
    REQUIRE(devices.write(0x1000f590, 4, 0x1201) == 0);
    CHECK(ram[0x100] == 0x5a);
    CHECK(reg(0x1000d010) == 0x110);
    CHECK(reg(0x1000d020) == 0);
    CHECK((reg(0x1000d000) & 0x100) == 0);
    CHECK((reg(0x1000e010) & 0x100) != 0);
    scratch[0] = 0xff;
    REQUIRE(devices.write(0x1000f590, 4, 0x1201) == 0);
    CHECK(ram[0x100] == 0x5a);
  }
  SUBCASE("explicit stop cancels deferred work without completion") {
    REQUIRE(devices.write(0x1000d000, 4, 0) == 0);
    REQUIRE(devices.write(0x1000f590, 4, 0x1201) == 0);
    CHECK(ram[0x100] == 0);
    CHECK(reg(0x1000d020) == 1);
    CHECK((reg(0x1000e010) & 0x100) == 0);
  }
  SUBCASE("priority and CTRL continue to gate deferred work") {
    REQUIRE(devices.write(0x1000e000, 4, 0) == 0);
    REQUIRE(devices.write(0x1000e020, 4, 0x80000000) == 0);
    REQUIRE(devices.write(0x1000f590, 4, 0) == 0);
    REQUIRE(devices.write(0x1000e000, 4, 1) == 0);
    CHECK(ram[0x100] == 0);
    REQUIRE(devices.write(0x1000e020, 4, 0x81000000) == 0);
    CHECK(ram[0x100] == 0x5a);
  }
  // SIF0 may be armed while paused but cannot accept a reply until resumed.
  REQUIRE(devices.write(0x1000f590, 4, 0x10000) == 0);
  REQUIRE(devices.write(0x1000c000, 4, 0x104) == 0);
  CHECK_FALSE(devices.sif0_ready());
  const auto reply = words({0x70000001, 0x200, 0, 0, 0x11223344, 0, 0, 0});
  CHECK(devices.receive_sif0(reply) == 3);
  CHECK(word(ram, 0x200) == 0);
  REQUIRE(devices.write(0x1000e020, 4, 0) == 0);
  REQUIRE(devices.write(0x1000f590, 4, 0) == 0);
  CHECK(devices.sif0_ready());
  REQUIRE(devices.receive_sif0(reply) == 0);
  CHECK(word(ram, 0x200) == 0x11223344);
  CHECK_FALSE(devices.sif0_ready());
  CHECK((reg(0x1000e010) & 0x20) != 0);
}

TEST_CASE(
    "VIF preserves command and upload fragments independently of packets") {
  const auto stream = words(
      {0x4a0201ff, 0x11223344, 0x55667788, 0xaabbccdd, 0xeeff0099, 0x07001234});
  // Every possible packet split includes half-instruction and half-command
  // boundaries, and the second MPG instruction wraps VU0 MicroMem.
  for (std::uint32_t split = 0; split <= stream.size(); ++split) {
    Fixture f;
    REQUIRE(f.vif.feed(std::span(stream).first(split)) == 0);
    REQUIRE(f.vif.feed(std::span(stream).subspan(split)) == 0);
    CHECK(word(f.micro, 4088) == 0x11223344);
    CHECK(word(f.micro, 4092) == 0x55667788);
    CHECK(word(f.micro) == 0xaabbccdd);
    CHECK(word(f.micro, 4) == 0xeeff0099);
    CHECK(f.reg(0x30) == 0x1234);
    CHECK(f.reg(0) == 0x40);
    CHECK(f.reg(0x60) == 0);
  }
}

TEST_CASE(
    "VIF numeric unpack formats sign extend replicate and align payloads") {
  struct Case {
    std::uint32_t command;
    std::vector<std::byte> payload;
    std::array<std::uint32_t, 4> expected;
  };
  const std::array cases{
      Case{0x60010000,
           words({0x81234567}),
           {0x81234567, 0x81234567, 0x81234567, 0x81234567}},
      Case{0x61010000,
           words({0x00008001}),
           {0xffff8001, 0xffff8001, 0xffff8001, 0xffff8001}},
      Case{0x62010000,
           words({0x80}),
           {0xffffff80, 0xffffff80, 0xffffff80, 0xffffff80}},
      Case{0x64010000, words({1, 2}), {1, 2, 1, 2}},
      Case{0x65010000,
           words({0x8001ffff}),
           {0xffffffff, 0xffff8001, 0xffffffff, 0xffff8001}},
      Case{0x66014000, words({0xff80}), {0x80, 0xff, 0x80, 0xff}},
      Case{0x6c010000, words({1, 2, 3, 4}), {1, 2, 3, 4}},
      Case{0x6d014000,
           words({0xffff8000, 0x12348001}),
           {0x8000, 0xffff, 0x8001, 0x1234}},
      Case{0x6e010000, words({0x7fff0180}), {0xffffff80, 1, 0xffffffff, 127}},
      Case{0x6f010000, words({0xffff}), {248, 248, 248, 128}}};
  for (const auto &c : cases) {
    CAPTURE(c.command);
    auto stream = words({c.command});
    stream.insert(stream.end(), c.payload.begin(), c.payload.end());
    const auto mark = words({0x07007788});
    stream.insert(stream.end(), mark.begin(), mark.end());
    Fixture f;
    for (const auto byte : stream)
      REQUIRE(f.vif.feed({&byte, 1}) == 0);
    for (std::uint32_t lane = 0; lane < 4; ++lane)
      CHECK(word(f.data, lane * 4) == c.expected[lane]);
    CHECK(f.reg(0x30) == 0x7788);
  }
}

TEST_CASE(
    "VIF skip cycles masks and difference mode preserve protected lanes") {
  Fixture f;
  std::fill(f.data.begin(), f.data.end(), 0xaa);
  REQUIRE(f.vif.feed(words({0x01000103, // CL3/WL1: write then skip two vectors.
                            0x30000000, 10,         20,  30,  40,
                            0x31000000, 100,        200, 300, 400,
                            0x20000000, 0xe4e4e4e4, // DATA, ROW, COL, protect
                            0x05000002, 0x7c020000, 1,   2,   3,
                            4,          5,          6,   7,   8})) == 0);
  CHECK(word(f.data) == 11);
  CHECK(word(f.data, 4) == 20);
  CHECK(word(f.data, 8) == 100);
  CHECK(word(f.data, 12) == 0xaaaaaaaa);
  CHECK(word(f.data, 48) == 16);
  CHECK(word(f.data, 52) == 20);
  CHECK(word(f.data, 56) == 100);
  CHECK(word(f.data, 60) == 0xaaaaaaaa);
  CHECK(word(f.data, 16) == 0xaaaaaaaa);
  CHECK(f.reg(0x100) == 16);
  CHECK(f.reg(0x110) == 20);
}

TEST_CASE("VIF zero NUM transfers 256 vectors and VIF1 has independent double "
          "buffering") {
  Fixture f(1);
  auto stream = words({0x03000010, 0x02000020, 0x60008000});
  for (std::uint32_t i = 0; i < 256; ++i) {
    const auto bytes = words({i});
    stream.insert(stream.end(), bytes.begin(), bytes.end());
  }
  REQUIRE(f.vif.feed(stream) == 0);
  CHECK(word(f.data, 16 * 16) == 0);
  CHECK(word(f.data, 271 * 16) == 255);
  CHECK(f.reg(0x60) == 0);
  CHECK(f.reg(0xc0) == 16);
  CHECK(f.reg(0xa0) == 16);
  CHECK(f.reg(0xb0) == 32);
  CHECK_FALSE(f.vif.bind(std::span(f.micro).first(4096),
                         std::span(f.data).first(4096)));
}

TEST_CASE("VIF reset discards partial payload without erasing VU memory") {
  Fixture f;
  REQUIRE(f.vif.feed(words({0x6c010000, 1, 2})) == 0);
  CHECK(f.reg(0) == 1);
  CHECK(f.reg(0x60) == 1);
  CHECK(word(f.data) == 0);
  REQUIRE(f.vif.write(0x10, 1) == 0);
  CHECK(f.reg(0) == 0);
  REQUIRE(f.vif.feed(words({0x62010000, 0x80, 0x07000001})) == 0);
  CHECK(word(f.data) == 0xffffff80);
  REQUIRE(f.vif.write(0x10, 1) == 0);
  CHECK(word(f.data) == 0xffffff80);
  REQUIRE(f.vif.feed(words({0x30000000, 123})) == 0);
  CHECK(f.reg(0x60) == 0);
}

TEST_CASE("VIF interface reset preserves ROW COL and configuration registers") {
  Fixture f;
  REQUIRE(f.vif.feed(
              words({0x01000203, 0x05000002, 0x07001234, 0x20000000, 0xaabbccdd,
                     0x30000000, 1, 2, 3, 4, 0x31000000, 5, 6, 7, 8})) == 0);
  REQUIRE(f.vif.write(0x20, 7) == 0);
  REQUIRE(f.vif.write(0x10, 1) == 0);
  CHECK(f.reg(0) == 0);
  CHECK(f.reg(0x20) == 0);
  CHECK(f.reg(0x30) == 0x1234);
  CHECK(f.reg(0x40) == 0x203);
  CHECK(f.reg(0x50) == 2);
  CHECK(f.reg(0x70) == 0xaabbccdd);
  CHECK(f.reg(0x80) == 0);
  for (unsigned i = 0; i < 4; ++i) {
    CHECK(f.reg(0x100 + i * 16) == i + 1);
    CHECK(f.reg(0x140 + i * 16) == i + 5);
  }
}

TEST_CASE(
    "VIF unsupported commands latch without replaying earlier committed work") {
  for (const auto unsupported :
       {0x09000000u, 0x63010000u, 0x14000000u, 0x50000001u, 0x02000001u}) {
    Fixture f;
    REQUIRE(f.vif.feed(words({0x60010000, 42, unsupported})) == 4);
    CHECK(word(f.data) == 42);
    CHECK((f.reg(0) & 0x2000) != 0);
    CHECK(f.vif.feed(words({0x60010000, 99})) == 4);
    CHECK(word(f.data) == 42);
    REQUIRE(f.vif.write(0x10, 1) == 0);
    CHECK(f.vif.feed(words({0x07001234})) == 0);
    CHECK(f.reg(0x30) == 0x1234);
  }
}

TEST_CASE(
    "VIF starts and waits execute exactly once with captured parameters") {
  Fixture f(1);
  struct Execution {
    std::vector<std::pair<std::uint32_t, bool>> calls;
    std::vector<bool> waits;
    static std::uint32_t start(void *p, std::uint32_t pc, bool resume) {
      static_cast<Execution *>(p)->calls.emplace_back(pc, resume);
      return 0;
    }
    static std::uint32_t wait(void *p, bool all) {
      static_cast<Execution *>(p)->waits.push_back(all);
      return 0;
    }
  } execution;
  REQUIRE(f.vif.bind(f.micro, f.data,
                     {&execution, Execution::start, Execution::wait}));
  REQUIRE(f.vif.feed(words({0x03000008, 0x02000010, 0x04000003, 0x14000005,
                            0x10000000, 0x11000000, 0x13000000})) == 0);
  REQUIRE(execution.calls.size() == 1);
  CHECK(execution.calls[0].first == 40);
  CHECK_FALSE(execution.calls[0].second);
  REQUIRE(execution.waits.size() == 2);
  CHECK_FALSE(execution.waits[0]);
  CHECK(execution.waits[1]);
  CHECK(f.reg(0xd0) == 3);
  CHECK(f.reg(0xe0) == 8);
  CHECK(f.reg(0xc0) == 24);
  CHECK(f.reg(0) == 0x80);
  REQUIRE(f.vif.feed(words({0x17000000})) == 0);
  REQUIRE(execution.calls.size() == 2);
  CHECK(execution.calls[1].second);
  CHECK(f.reg(0xe0) == 24);
  CHECK(f.reg(0xc0) == 8);
}

TEST_CASE(
    "VIF DMA normal chain and TTE deliver ordered streams before completion") {
  std::vector<std::uint8_t> ram(0x02000000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  Fixture f;
  REQUIRE(devices.bind_vif(0, std::span(f.micro).first(4096),
                           std::span(f.data).first(4096)));
  auto load = [&](std::uint32_t at, const std::vector<std::byte> &bytes) {
    std::memcpy(ram.data() + at, bytes.data(), bytes.size());
  };
  auto reg = [&](std::uint32_t a) {
    unsigned __int128 bits{};
    REQUIRE(devices.read(a, 4, bits) == 0);
    return static_cast<std::uint32_t>(bits);
  };
  load(0x100, words({0x60010000, 123, 0x07001234, 0}));
  REQUIRE(devices.write(0x10008010, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10008020, 4, 1) == 0);
  REQUIRE(devices.write(0x10008000, 4, 0x101) == 0);
  CHECK(word(f.data) == 123);
  CHECK(reg(0x10003830) == 0x1234);
  CHECK(reg(0x10008020) == 0);
  CHECK(reg(0x10008010) == 0x110);
  CHECK((reg(0x1000e010) & 1) != 0);
  // END tag upper half contains UNPACK and its scalar; payload is NOPs.
  load(0x200, words({0x70000001, 0, 0x60010001, 456, 0, 0, 0, 0}));
  REQUIRE(devices.write(0x10008030, 4, 0x200) == 0);
  REQUIRE(devices.write(0x10008000, 4, 0x145) == 0);
  CHECK(word(f.data, 16) == 456);
  CHECK((reg(0x10008000) & 0x100) == 0);
  // Missing source validation precedes all command effects and completion.
  REQUIRE(devices.write(0x10008010, 4, 0x02000000) == 0);
  REQUIRE(devices.write(0x10008020, 4, 1) == 0);
  REQUIRE(devices.write(0x1000e010, 4, 1) == 0);
  CHECK(devices.write(0x10008000, 4, 0x101) == 3);
  CHECK((reg(0x1000e010) & 1) == 0);
  CHECK(devices.write(0x10004000, 1, 0) == 3);
  CHECK(devices.write(0x10004004, 16, 0) == 3);
}

TEST_CASE(
    "VIF1 DMA and wide FIFO writes retain independent full-size storage") {
  std::vector<std::uint8_t> ram(0x02000000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  Fixture f0, f1(1);
  REQUIRE(devices.bind_vif(0, std::span(f0.micro).first(4096),
                           std::span(f0.data).first(4096)));
  REQUIRE(devices.bind_vif(1, f1.micro, f1.data));
  // The MPG header is the last word of one DMA; both instruction words
  // arrive in the next write. DMA completion is not command completion.
  const auto first = words({0, 0, 0, 0x4a0107ff});
  std::memcpy(ram.data() + 0x100, first.data(), first.size());
  REQUIRE(devices.write(0x10009010, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10009020, 4, 1) == 0);
  REQUIRE(devices.write(0x10009000, 4, 0x101) == 0);
  unsigned __int128 out{};
  REQUIRE(devices.read(0x10003c60, 4, out) == 0);
  CHECK(out == 1);
  REQUIRE(devices.write(0x10005000, 8, 0x1122334455667788ULL) == 0);
  CHECK(word(f1.micro, 16376) == 0x55667788);
  CHECK(word(f1.micro, 16380) == 0x11223344);
  CHECK(word(f0.micro, 4088) == 0);
  // A quadword FIFO write carries four commands in low-to-high word order.
  REQUIRE(devices.write(0x10005000, 16, 0x0200002003000010ULL,
                        0x000000000700beefULL) == 0);
  REQUIRE(devices.read(0x10003ca0, 4, out) == 0);
  CHECK(out == 16);
  REQUIRE(devices.read(0x10003cb0, 4, out) == 0);
  CHECK(out == 32);
  REQUIRE(devices.read(0x10003c30, 4, out) == 0);
  CHECK(out == 0xbeef);
  REQUIRE(devices.read(0x10003830, 4, out) == 0);
  CHECK(out == 0);
  // Absent VU1 and GIF providers must not turn activation/wait into success.
  CHECK(devices.write(0x10005000, 4, 0x14000000) == 4);
  REQUIRE(devices.write(0x10003c10, 4, 1) == 0);
  CHECK(devices.write(0x10005000, 4, 0x13000000) == 4);
}

TEST_CASE(
    "VIF masked command interrupts and unmasked MARK have distinct stalls") {
  Fixture f;
  REQUIRE(f.vif.write(0x20, 1) == 0);
  REQUIRE(f.vif.feed(words({0x87001234})) == 0);
  CHECK(f.reg(0x30) == 0x1234);
  CHECK(f.reg(0) == 0x40);
  REQUIRE(f.vif.write(0x20, 0) == 0);
  CHECK(f.vif.feed(words({0x80000000})) == 0);
  CHECK((f.reg(0) & 0xc00) == 0xc00);
  CHECK(f.reg(0x30) == 0x1234);
  REQUIRE(f.vif.write(0x10, 8) == 0);
  REQUIRE(f.vif.feed(words({0x87005678, 0x0700abcd})) == 0);
  CHECK((f.reg(0) & 0xc00) == 0x800);
  CHECK(f.reg(0x30) == 0xabcd);
}

TEST_CASE("VIF V3 lookahead is retained and final undefined lanes are packet "
          "invariant") {
  struct Case {
    std::uint32_t command;
    std::vector<std::byte> input;
    std::array<std::uint32_t, 8> expected;
  };
  const std::array cases{
      Case{0x68020000, words({1, 2, 3, 4, 5, 6}), {1, 2, 3, 4, 4, 5, 6, 0}},
      Case{0x69020000,
           words({0x80010001, 0x80000003, 0xffff0005}),
           {1, 0xffff8001, 3, 0xffff8000, 0xffff8000, 5, 0xffffffff, 0}},
      Case{0x6a020000,
           words({0x80030201, 0x0000ff05}),
           {1, 2, 3, 0xffffff80, 0xffffff80, 5, 0xffffffff, 0}}};
  for (const auto &c : cases) {
    auto stream = words({c.command});
    stream.insert(stream.end(), c.input.begin(), c.input.end());
    const auto tail = words({0x07001234});
    stream.insert(stream.end(), tail.begin(), tail.end());
    for (std::uint32_t split = 0; split <= stream.size(); ++split) {
      Fixture f;
      REQUIRE(f.vif.feed(std::span(stream).first(split)) == 0);
      REQUIRE(f.vif.feed(std::span(stream).subspan(split)) == 0);
      for (std::uint32_t lane = 0; lane < 8; ++lane)
        CHECK(word(f.data, lane * 4) == c.expected[lane]);
      CHECK(f.reg(0x30) == 0x1234);
    }
  }
}

TEST_CASE("VIF filling slots consume no input and use their own mask columns") {
  Fixture f;
  const auto stream =
      words({0x01000402, 0x30000000, 10, 20, 30, 40, 0x31000000, 100, 200, 300,
             400, 0x20000000, 0xaa550000, 0x7e060000, 0x04030201, 0x08070605,
             0x0c0b0a09, 0x100f0e0d, 0x0700abcd});
  for (auto byte : stream)
    REQUIRE(f.vif.feed({&byte, 1}) == 0);
  const std::array<std::uint32_t, 24> expected{
      1,   2,   3,   4,   5, 6,  7,  8,  10, 20, 30, 40,
      400, 400, 400, 400, 9, 10, 11, 12, 13, 14, 15, 16};
  for (std::uint32_t i = 0; i < expected.size(); ++i)
    CHECK(word(f.data, i * 4) == expected[i]);
  CHECK(f.reg(0x30) == 0xabcd);
  CHECK(f.reg(0x60) == 0);
  // CL=0, WL=0 means a 256-output fill cycle with no input at all.
  REQUIRE(f.vif.feed(words({0x01000000, 0x20000000, 0x55555555, 0x7c000000})) ==
          0);
  CHECK(word(f.data, 255 * 16) == 10);
  CHECK(word(f.data, 255 * 16 + 12) == 40);
  CHECK(f.reg(0x60) == 0);
  CHECK((f.reg(0) & 3) == 0);
}

TEST_CASE("VIF V3 lookahead survives source-free filling slots") {
  const auto stream =
      words({0x01000301, 0x68040000, 1, 2, 3, 4, 5, 6, 0x07005678});
  for (std::uint32_t split = 0; split <= stream.size(); ++split) {
    Fixture f;
    REQUIRE(f.vif.feed(std::span(stream).first(split)) == 0);
    REQUIRE(f.vif.feed(std::span(stream).subspan(split)) == 0);
    CHECK(word(f.data) == 1);
    CHECK(word(f.data, 8) == 3);
    CHECK(word(f.data, 12) == 4);
    for (std::uint32_t offset = 16; offset < 48; offset += 4)
      CHECK(word(f.data, offset) == 0);
    CHECK(word(f.data, 48) == 4);
    CHECK(word(f.data, 56) == 6);
    CHECK(word(f.data, 60) == 0);
    CHECK(f.reg(0x30) == 0x5678);
    CHECK(f.reg(0x60) == 0);
  }
}

TEST_CASE("VIF IRQ waits for payload completion and resumes queued FIFO once") {
  Fixture f;
  REQUIRE(f.vif.feed(words({0xec010000, 1, 2})) == 0);
  CHECK_FALSE(f.vif.interrupt());
  REQUIRE(f.vif.feed(words({3, 4, 0x60010001, 42})) == 0);
  CHECK(f.vif.interrupt());
  CHECK(f.vif.stalled());
  CHECK(word(f.data) == 1);
  CHECK(word(f.data, 16) == 0);
  CHECK((f.reg(0) >> 24) == 1);
  REQUIRE(f.vif.write(0x10, 8) == 0);
  CHECK_FALSE(f.vif.interrupt());
  CHECK_FALSE(f.vif.stalled());
  CHECK(word(f.data, 16) == 42);
  CHECK((f.reg(0) >> 24) == 0);
  REQUIRE(f.vif.write(0x10, 8) == 0);
  CHECK(word(f.data, 16) == 42);
}

TEST_CASE("VIF DMA IRQ retains captured suffix and publishes completion after "
          "resume") {
  std::vector<std::uint8_t> ram(0x02000000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  Fixture f;
  REQUIRE(devices.bind_vif(0, std::span(f.micro).first(4096),
                           std::span(f.data).first(4096)));
  const auto stream =
      words({0xe0010000, 17, 0x60010001, 34, 0x07001234, 0, 0, 0});
  std::memcpy(ram.data() + 0x100, stream.data(), stream.size());
  auto reg = [&](std::uint32_t address) {
    unsigned __int128 out{};
    REQUIRE(devices.read(address, 4, out) == 0);
    return static_cast<std::uint32_t>(out);
  };
  REQUIRE(devices.write(0x10008010, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10008020, 4, 2) == 0);
  REQUIRE(devices.write(0x10008000, 4, 0x101) == 0);
  CHECK(word(f.data) == 17);
  CHECK(word(f.data, 16) == 0);
  CHECK((reg(0x10003800) & 0xc00) == 0xc00);
  CHECK((reg(0x10008000) & 0x100) != 0);
  CHECK(reg(0x10008010) == 0x100);
  CHECK(reg(0x10008020) == 2);
  CHECK((reg(0x1000e010) & 1) == 0);
  CHECK((reg(0x1000f000) & 16) != 0);
  REQUIRE(devices.write(0x1000f010, 4, 16) == 0);
  CHECK(devices.interrupt_lines() == 0x400);
  // Modifying source RAM cannot replace input already captured at acceptance.
  ram[0x10c] = 99;
  CHECK(devices.write(0x10008000, 4, 0x101) == 3);
  CHECK(devices.write(0x10004000, 4, 0) == 3);
  REQUIRE(devices.write(0x1000f000, 4, 16) == 0);
  REQUIRE(devices.write(0x1000e000, 4, 0) == 0);
  REQUIRE(devices.write(0x10003810, 4, 8) == 0);
  CHECK(word(f.data, 16) == 0);
  REQUIRE(devices.write(0x1000e020, 4, 0x80000000) == 0);
  REQUIRE(devices.write(0x1000e000, 4, 1) == 0);
  CHECK(word(f.data, 16) == 0);
  REQUIRE(devices.write(0x1000e020, 4, 0x80010000) == 0);
  CHECK(word(f.data, 16) == 34);
  CHECK(reg(0x10003830) == 0x1234);
  CHECK((reg(0x10003800) & 0xc00) == 0);
  CHECK((reg(0x10008000) & 0x100) == 0);
  CHECK(reg(0x10008010) == 0x120);
  CHECK(reg(0x10008020) == 0);
  CHECK((reg(0x1000e010) & 1) != 0);
  CHECK(devices.interrupt_lines() == 0);
}

TEST_CASE("VIF chain TTE IRQ exposes decoded CALL state and resumes without "
          "refetch") {
  std::vector<std::uint8_t> ram(0x02000000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  Fixture f;
  REQUIRE(devices.bind_vif(0, std::span(f.micro).first(4096),
                           std::span(f.data).first(4096)));
  auto load = [&](std::uint32_t at, const std::vector<std::byte> &data) {
    std::memcpy(ram.data() + at, data.data(), data.size());
  };
  auto reg = [&](std::uint32_t address) {
    unsigned __int128 out{};
    REQUIRE(devices.read(address, 4, out) == 0);
    return static_cast<std::uint32_t>(out);
  };
  load(0x100, words({0x50000001, 0x200, 0x80000000, 0, 0x60010000, 11, 0, 0}));
  load(0x120, words({0x70000000, 0, 0, 0}));
  load(0x200, words({0x60000001, 0, 0, 0, 0x60010001, 22, 0, 0}));
  REQUIRE(devices.write(0x10008030, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10008000, 4, 0x145) == 0);
  CHECK(reg(0x10008030) == 0x200);
  CHECK(reg(0x10008040) == 0x120);
  CHECK((reg(0x10008000) & 0x30) == 0x10);
  CHECK(reg(0x10008020) == 1);
  CHECK(word(f.data) == 0);
  // All source tags and bytes were checked/captured before side effects.
  std::fill(ram.begin() + 0x200, ram.begin() + 0x220, 0xff);
  REQUIRE(devices.write(0x10003810, 4, 8) == 0);
  CHECK(word(f.data) == 11);
  CHECK(word(f.data, 16) == 22);
  CHECK(reg(0x10008030) == 0x120);
  CHECK((reg(0x10008000) & 0x130) == 0);
  CHECK((reg(0x1000e010) & 1) == 1);
}

TEST_CASE(
    "VIF IRQ cannot replay completed starts and MARK bypasses its stall") {
  Fixture f;
  struct Execution {
    std::uint32_t calls{};
    static std::uint32_t start(void *owner, std::uint32_t, bool) {
      ++static_cast<Execution *>(owner)->calls;
      return 0;
    }
  } execution;
  REQUIRE(f.vif.bind(std::span(f.micro).first(4096),
                     std::span(f.data).first(4096),
                     {&execution, Execution::start}));
  REQUIRE(f.vif.feed(words({0x94000000, 0x07001234, 0x14000000})) == 0);
  CHECK(execution.calls == 1);
  CHECK(f.reg(0x30) == 0x1234);
  CHECK(f.vif.stalled());
  REQUIRE(f.vif.write(0x10, 8) == 0);
  CHECK(execution.calls == 2);
  REQUIRE(f.vif.write(0x10, 8) == 0);
  CHECK(execution.calls == 2);
  REQUIRE(f.vif.feed(words({0x80000000})) == 0);
  const auto mark = words({0x0700abcd});
  REQUIRE(f.vif.feed(std::span(mark).first(2)) == 0);
  REQUIRE(f.vif.feed(std::span(mark).subspan(2)) == 0);
  CHECK(f.reg(0x30) == 0xabcd);
  CHECK(f.vif.stalled());
}

TEST_CASE("VIF bounded FIFO overflow rejects before effects and explicit DMA "
          "stop discards only its suffix") {
  Fixture f;
  REQUIRE(f.vif.feed(words({0x80000000})) == 0);
  const std::array<std::byte, 128> full{};
  REQUIRE(f.vif.feed(full) == 0);
  CHECK((f.reg(0) >> 24) == 8);
  CHECK(f.vif.feed(words({0})) == 3);
  CHECK((f.reg(0) >> 24) == 8);
  REQUIRE(f.vif.write(0x10, 8) == 0);
  CHECK(f.reg(0) == 0);
  std::vector<std::uint8_t> ram(0x02000000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  REQUIRE(devices.bind_vif(0, std::span(f.micro).first(4096),
                           std::span(f.data).first(4096)));
  const auto stream = words({0x80000000, 0x60010000, 42, 0});
  std::memcpy(ram.data() + 0x100, stream.data(), stream.size());
  REQUIRE(devices.write(0x10008010, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10008020, 4, 1) == 0);
  REQUIRE(devices.write(0x10008000, 4, 0x101) == 0);
  REQUIRE(devices.write(0x10008000, 4, 0) == 0);
  REQUIRE(devices.write(0x10003810, 4, 8) == 0);
  CHECK(word(f.data) == 0);
  unsigned __int128 status{};
  REQUIRE(devices.read(0x1000e010, 4, status) == 0);
  CHECK((status & 1) == 0);
}

TEST_CASE("VIF terminal DMA failure publishes its accepted prefix without "
          "completion") {
  Fixture f;
  std::vector<std::uint8_t> ram(0x02000000);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  REQUIRE(devices.bind_vif(0, std::span(f.micro).first(4096),
                           std::span(f.data).first(4096)));
  const auto stream = words({0x60010000, 17, 0x09000000, 0});
  std::memcpy(ram.data() + 0x100, stream.data(), stream.size());
  REQUIRE(devices.write(0x10008010, 4, 0x100) == 0);
  REQUIRE(devices.write(0x10008020, 4, 1) == 0);
  CHECK(devices.write(0x10008000, 4, 0x101) == 4);
  CHECK(word(f.data) == 17);
  unsigned __int128 status{};
  REQUIRE(devices.read(0x10008000, 4, status) == 0);
  CHECK((status & 0x100) != 0);
  REQUIRE(devices.read(0x1000e010, 4, status) == 0);
  CHECK((status & 1) == 0);
  CHECK(devices.write(0x10003810, 4, 8) == 4);
  CHECK(word(f.data) == 17);
}

TEST_CASE("VIF1 reverse GS DMA commits bounded responses before completion") {
  struct Source {
    std::uint32_t left = 65552, offset{}, calls{}, fail_call{};
    static std::uint32_t read(void *p, std::span<std::byte> bytes,
                              std::uint32_t &available) {
      auto &s = *static_cast<Source *>(p);
      if (!bytes.empty()) {
        ++s.calls;
        if (s.calls == s.fail_call)
          return 4;
        if (bytes.size() > s.left)
          return 3;
        for (unsigned i = 0; i < bytes.size(); ++i)
          bytes[i] = std::byte((s.offset + i) & 255);
        s.offset += bytes.size();
        s.left -= bytes.size();
      }
      available = s.left;
      return 0;
    }
  } source;
  std::vector<std::uint8_t> ram(0x2000000, 0x5a);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  EeDevices devices(view);
  reemotion::gs::Port port{};
  port.owner = &source;
  port.read_fifo = Source::read;
  devices.bind_graphics(port);
  auto write = [&](unsigned a, unsigned v) { return devices.write(a, 4, v); };
  auto read = [&](unsigned a) {
    unsigned __int128 v{};
    CHECK(devices.read(a, 4, v) == 0);
    return unsigned(v);
  };
  CHECK(write(0x10003800, 1 << 23) == 3); // FDR is VIF1 only.
  REQUIRE(write(0x10003c00, 1 << 23) == 0);
  CHECK((read(0x10003c00) >> 24 & 31) == 16);
  CHECK(devices.write(0x10005000, 4, 0) ==
        3); // Forward input cannot overtake reversal.
  REQUIRE(write(0x1000e000, 1) == 0);
  REQUIRE(write(0x10009010, 0x100) == 0);
  REQUIRE(write(0x10009020, 4097) == 0);
  REQUIRE(write(0x10009000, 0x100) == 0);
  CHECK(source.calls == 2);
  CHECK(read(0x10009010) == 0x10110);
  CHECK(read(0x10009020) == 0);
  CHECK((read(0x10009000) & 0x100) == 0);
  CHECK((read(0x1000e010) & 2) == 2);
  CHECK((read(0x10003c00) >> 24 & 31) == 0);
  for (unsigned n = 0; n < 65552; ++n)
    CHECK(ram[0x100 + n] == (n & 255));
  CHECK(ram[0xff] == 0x5a);
  CHECK(ram[0x10110] == 0x5a);
  source = {16, 0, 0, 0};
  unsigned __int128 value{};
  REQUIRE(devices.read(0x10005000, 16, value) == 0);
  CHECK(std::uint64_t(value) == 0x0706050403020100ULL);
  CHECK(std::uint64_t(value >> 64) == 0x0f0e0d0c0b0a0908ULL);
  REQUIRE(write(0x1000e010, 2) == 0);
  source = {65552, 0, 0, 2};
  REQUIRE(write(0x10009010, 0x20000) == 0);
  REQUIRE(write(0x10009020, 4097) == 0);
  CHECK(write(0x10009000, 0x100) == 4);
  CHECK(source.calls == 2);
  CHECK(read(0x10009010) == 0x30000);
  CHECK(read(0x10009020) == 1);
  CHECK((read(0x10009000) & 0x100) == 0x100);
  CHECK((read(0x1000e010) & 2) == 0);
  CHECK(ram[0x20000] == 0);
  CHECK(ram[0x2ffff] == 255);
  CHECK(ram[0x30000] == 0x5a);
  source = {16, 0, 0, 0};
  REQUIRE(write(0x10009010, 0x2000000) == 0);
  REQUIRE(write(0x10009020, 1) == 0);
  CHECK(write(0x10009000, 0x100) == 3);
  CHECK(source.calls == 0);
  REQUIRE(write(0x10003c10, 1) == 0);
  CHECK(read(0x10003c00) == 0);
}

TEST_CASE("VIF DIRECT and DIRECTHL preserve every split and GIF backpressure") {
  for (auto command : {0x50000002u, 0x51000002u}) {
    auto input = words({command, 0x8000, 0, 0, 0, 0x8000, 0, 0, 0, 0x07001234});
    for (std::uint32_t split = 0; split <= input.size(); ++split) {
      Fixture f(1);
      struct Capture {
        std::vector<std::byte> bytes;
        bool ready{};
        GifOperation op{};
      } capture;
      REQUIRE(f.vif.bind(f.micro, f.data,
                         {&capture, nullptr, nullptr, nullptr,
                          [](void *p, GifOperation op, std::uint32_t,
                             std::span<const std::byte> bytes) {
                            auto &s = *static_cast<Capture *>(p);
                            s.op = op;
                            if (!s.ready)
                              return 5u;
                            s.bytes.insert(s.bytes.end(), bytes.begin(),
                                           bytes.end());
                            return 0u;
                          }}));
      // consume() retains an arbitrary DMA suffix; the small FIFO has a
      // separate finite capacity which this test deliberately does not bypass.
      auto a = f.vif.consume(std::span(input).first(split));
      REQUIRE(a.status == 0);
      capture.ready = true;
      auto b = f.vif.consume(std::span(input).first(split).subspan(a.consumed));
      REQUIRE(b.status == 0);
      REQUIRE(f.vif.consume(std::span(input).subspan(split)).status == 0);
      REQUIRE(capture.bytes.size() == 32);
      CHECK(std::equal(capture.bytes.begin(), capture.bytes.end(),
                       input.begin() + 4));
      CHECK(capture.op == (command == 0x50000002u ? GifOperation::path2
                                                  : GifOperation::direct_hl));
      CHECK(f.reg(0x30) == 0x1234);
      CHECK((f.reg(0) & 8) == 0);
    }
  }
}
TEST_CASE("VIF DIRECT zero immediate means 65536 quadwords and IRQ waits for "
          "payload") {
  Fixture f(1);
  std::uint32_t count{};
  REQUIRE(f.vif.bind(f.micro, f.data,
                     {&count, nullptr, nullptr, nullptr,
                      [](void *p, GifOperation, std::uint32_t,
                         std::span<const std::byte> bytes) {
                        *static_cast<std::uint32_t *>(p) += bytes.size();
                        return 0u;
                      }}));
  REQUIRE(f.vif.feed(words({0xd0000000})) == 0);
  std::vector<std::byte> payload(65536 * 16);
  REQUIRE(f.vif.consume(std::span(payload).first(payload.size() - 16)).status ==
          0);
  CHECK_FALSE(f.vif.interrupt());
  REQUIRE(f.vif.consume(std::span(payload).last(16)).status == 0);
  CHECK(f.vif.interrupt());
  CHECK(f.vif.stalled());
  CHECK(count == 1048576);
}
