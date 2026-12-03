#include "iop_hardware.hpp"
#include "ipu_idct.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/ee_ipu.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#include <stop_token>
#include <string>
#include <vector>
using namespace reemotion::runtime;

namespace {
struct IpuDeviceFixture {
  std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(32 * 1024 * 1024);
  ReEmotionMemoryViewV1 view{};
  EeIpu ipu;
  EeDevices d{view};
  explicit IpuDeviceFixture(const std::stop_token *stop = nullptr) {
    view.ram = ram.data();
    REQUIRE(d.bind_ipu(ipu, stop));
  }
  unsigned read(unsigned a) {
    REQUIRE(d.advance_ipu(d.time_fp8()));
    unsigned __int128 value{};
    REQUIRE(d.read(a, 4, value) == 0);
    return value;
  }
  void source(unsigned address, unsigned qw, unsigned chcr = 0x101) {
    REQUIRE(d.write(0x1000b410, 4, address) == 0);
    REQUIRE(d.write(0x1000b420, 4, qw) == 0);
    REQUIRE(d.write(0x1000b400, 4, chcr) == 0);
    REQUIRE(d.advance_ipu(d.time_fp8()));
  }
  void target(unsigned address, unsigned qw) {
    REQUIRE(d.write(0x1000b010, 4, address) == 0);
    REQUIRE(d.write(0x1000b020, 4, qw) == 0);
    REQUIRE(d.write(0x1000b000, 4, 0x100) == 0);
    REQUIRE(d.advance_ipu(d.time_fp8()));
  }
  void black() {
    std::fill_n(ram.begin() + 0x1000, 256, 16);
    std::fill_n(ram.begin() + 0x1100, 128, 128);
  }
};
} // namespace

TEST_CASE("IPU accepts SDK doubleword command writes using only low32 bits") {
  EeIpu narrow, wide;
  std::array<std::byte, 16> bytes{};
  for (unsigned i = 0; i < bytes.size(); ++i)
    bytes[i] = std::byte(0x20 + i);
  for (auto *device : {&narrow, &wide}) {
    REQUIRE(device->write(0x10002010, 4, 0x40000000) == 0);
    REQUIRE(device->input(bytes) == bytes.size());
  }
  REQUIRE(narrow.write(0x10002000, 4, 0x40000008) == 0);
  REQUIRE(wide.write(0x10002000, 8, UINT64_C(0xdeadbeef40000008)) == 0);
  unsigned __int128 a{}, b{};
  REQUIRE(narrow.read(0x10002000, 8, a) == 0);
  REQUIRE(wide.read(0x10002000, 8, b) == 0);
  CHECK(a == 0x21222324);
  CHECK(b == a);
  REQUIRE(wide.write(0x10002000, 8, UINT64_C(0xcafebabe00000000)) == 0);
  CHECK(wide.input_space() == 128);
  REQUIRE(wide.read(0x10002020, 4, b) == 0);
  CHECK(b == 0);
  // This admission is only for the documented command register width.
  CHECK(wide.write(0x10002010, 8, 0x40000000) == 3);
  CHECK(wide.write(0x10002004, 8, 0) == 3);
  CHECK(wide.write(0x10002000, 16, 0) == 3);
}

TEST_CASE("IPU executes on EE without changing the accepted clock") {
  IpuDeviceFixture f;
  REQUIRE(f.d.advance(100));
  f.black();
  f.target(0x2000, 64);
  REQUIRE(f.d.write(0x10002000, 4, 0x70000001) == 0);
  f.source(0x1000, 24);
  CHECK(f.d.time_fp8() == 100);
  CHECK(f.read(0x1000b420) == 0);
  CHECK(f.read(0x1000b020) == 0);
  CHECK((f.read(0x1000b400) & 0x100) == 0);
  CHECK((f.read(0x1000b000) & 0x100) == 0);
  CHECK((f.read(0x1000e010) & 0x18) == 0x18);
  CHECK((f.read(0x1000f000) & 0x100) != 0);
  for (unsigned i = 0; i < 256; ++i) {
    CHECK(f.ram[0x2000 + i * 4] == 0);
    CHECK(f.ram[0x2003 + i * 4] == 128);
  }
}

TEST_CASE(
    "IPU DMA start arms an owner event without advancing or copying RAM") {
  IpuDeviceFixture f;
  REQUIRE(f.d.advance_ipu(100));
  REQUIRE(f.d.write(0x1000b410, 4, 0x1000) == 0);
  REQUIRE(f.d.write(0x1000b420, 4, 16) == 0);
  CHECK_FALSE(f.d.ipu_service_pending());
  REQUIRE(f.d.write(0x1000b400, 4, 0x101) == 0);
  CHECK(f.d.ipu_service_pending());
  CHECK(f.ipu.input_space() == 128);
  CHECK(f.d.time_fp8() == 100);
  unsigned __int128 remaining{};
  REQUIRE(f.d.read(0x1000b420, 4, remaining) == 0);
  CHECK(remaining == 16);
  // The caller supplies the actual retired EE time at the next observation;
  // the device neither invents a deadline nor charges a per-macroblock delay.
  std::fill_n(f.ram.begin() + 0x1000, 128, 0x42);
  REQUIRE(f.d.advance_ipu(114));
  CHECK_FALSE(f.d.ipu_service_pending());
  CHECK(f.read(0x1000b420) == 8);
  REQUIRE(f.d.write(0x10002000, 4, 0x40000000) == 0);
  CHECK(f.read(0x10002000) == 0x42424242);
}

TEST_CASE(
    "IPU source suffix remains guest owned behind real FIFO backpressure") {
  IpuDeviceFixture f;
  std::fill_n(f.ram.begin() + 0x1000, 256, 0x11);
  f.source(0x1000, 16);
  CHECK(f.read(0x1000b420) == 8);
  CHECK(f.read(0x1000b410) == 0x1080);
  CHECK((f.read(0x1000b400) & 0x100) != 0);
  CHECK((f.read(0x1000e010) & 0x10) == 0);
  std::fill_n(f.ram.begin() + 0x1000, 128, 0);
  std::fill_n(f.ram.begin() + 0x1080, 128, 0x33);
  REQUIRE(f.d.write(0x10002000, 4, 0x40000000) == 0);
  CHECK(f.read(0x10002000) == 0x11111111);
  REQUIRE(f.d.write(0x10002000, 4, 0) == 0);
  CHECK(f.read(0x1000b420) == 0);
  REQUIRE(f.d.write(0x10002000, 4, 0x40000000) == 0);
  CHECK(f.read(0x10002000) == 0x33333333);
}

TEST_CASE(
    "IPU input completion precedes output and DMA3 commits actual prefixes") {
  IpuDeviceFixture f;
  f.black();
  REQUIRE(f.d.write(0x1000e000, 4, 0x31) == 0);
  REQUIRE(f.d.write(0x10002000, 4, 0x70000001) == 0);
  f.source(0x1000, 24);
  CHECK(f.read(0x1000b420) == 0);
  CHECK((f.read(0x10002010) & 0x800000f0) == 0x80000080);
  CHECK((f.read(0x1000e010) & 0x10) != 0);
  for (unsigned chunk = 0; chunk < 8; ++chunk) {
    f.target(0x2000 + chunk * 128, 8);
    CHECK(f.read(0x1000b020) == 0);
    CHECK(f.read(0x1000e060) == 0x2080 + chunk * 128);
    CHECK(f.ram[0x2003 + chunk * 128] == 128);
    if (chunk < 7) {
      CHECK(f.ram[0x2083 + chunk * 128] == 0);
      if (chunk < 6)
        CHECK((f.read(0x10002010) & 0x80000000) != 0);
    }
  }
  CHECK((f.read(0x10002010) & 0x80000000) == 0);
}

TEST_CASE("IPU DMA3 waits for output without completing or touching RAM") {
  IpuDeviceFixture f;
  f.target(0x2000, 1);
  REQUIRE(f.d.advance_ipu(1000));
  CHECK(f.read(0x1000b020) == 1);
  CHECK((f.read(0x1000b000) & 0x100) != 0);
  CHECK((f.read(0x1000e010) & 8) == 0);
  CHECK(f.ram[0x2000] == 0);
}

TEST_CASE("IPU source gates prevent capture until enabled") {
  for (unsigned gate : {0x1000e000u, 0x1000f590u, 0x1000e020u}) {
    IpuDeviceFixture f;
    std::fill_n(f.ram.begin() + 0x1000, 256, 0x11);
    f.source(0x1000, 16); // First128 bytes are accepted, suffix stays owned.
    const unsigned paused = gate == 0x1000e000   ? 0
                            : gate == 0x1000f590 ? 0x10000
                                                 : 0x80000000;
    const unsigned active = gate == 0x1000e000   ? 1
                            : gate == 0x1000f590 ? 0
                                                 : 0x80100000;
    REQUIRE(f.d.write(gate, 4, paused) == 0);
    REQUIRE(f.d.write(0x10002000, 4, 0) == 0);
    CHECK(f.read(0x1000b420) == 8);
    std::fill_n(f.ram.begin() + 0x1080, 128, 0x33);
    REQUIRE(f.d.write(gate, 4, active) == 0);
    CHECK(f.read(0x1000b420) == 0);
    REQUIRE(f.d.write(0x10002000, 4, 0x40000000) == 0);
    CHECK(f.read(0x10002000) == 0x33333333);
  }
}

TEST_CASE(
    "IPU DMA4 chain reads future tags only after FIFO credit and honors TIE") {
  IpuDeviceFixture f;
  const std::uint32_t first[4]{0x30000008, 0x1000, 0, 0};
  const std::uint32_t next[4]{0xb0000001, 0x2000, 0, 0};
  std::memcpy(f.ram.data() + 0x800, first, 16);
  std::memcpy(f.ram.data() + 0x810, next, 16);
  REQUIRE(f.d.write(0x1000e010, 4, 1u << 20) == 0);
  REQUIRE(f.d.write(0x1000b430, 4, 0x800) == 0);
  REQUIRE(f.d.write(0x1000b400, 4, 0x185) == 0);
  REQUIRE(f.d.advance_ipu(f.d.time_fp8()));
  CHECK(f.read(0x1000b430) == 0x810);
  CHECK((f.read(0x1000b400) & 0x100) != 0);
  const std::uint32_t replacement[4]{0xb0000001, 0x3000, 0, 0};
  std::memcpy(f.ram.data() + 0x810, replacement, 16);
  REQUIRE(f.d.write(0x10002010, 4, 0x40000000) == 0);
  CHECK(f.read(0x1000b430) == 0x820);
  CHECK(f.read(0x1000b410) == 0x3010);
  CHECK(f.read(0x1000b420) == 0);
  CHECK((f.read(0x1000b400) & 0x100) == 0);
  CHECK((f.d.interrupt_lines() & 0x800) != 0);
}

TEST_CASE(
    "IPU reset preserves accepted DMA input and remains independent of SPU2") {
  IpuDeviceFixture f;
  f.black();
  REQUIRE(f.d.write(0x10002000, 4, 0x70000001) == 0);
  f.source(0x1000, 24);
  CHECK(f.read(0x1000b410) == 0x1180);
  IopHardware sound;
  REQUIRE(sound.initialize());
  REQUIRE(sound.write(0x1f90019a, 2, 0x8020) == 0);
  sound.reset();
  CHECK((f.read(0x10002010) & 0x80000000) != 0);
  REQUIRE(sound.write(0x1f90019a, 2, 0x8020) == 0);
  REQUIRE(f.d.write(0x10002010, 4, 0x40000000) == 0);
  unsigned control{};
  REQUIRE(sound.read(0x1f90019a, 2, control) == 0);
  CHECK(control == 0x8020);
  CHECK(f.read(0x10002010) == 0);
  CHECK(f.read(0x1000b410) == 0x1180);
}

TEST_CASE(
    "IPU DMA4 rejects unsupported tag stacks and stopping never invents IRQ") {
  for (unsigned id : {5u, 6u}) {
    IpuDeviceFixture f;
    const std::uint32_t tag[4]{(id << 28) | 1, 0x1000, 0, 0};
    std::memcpy(f.ram.data() + 0x800, tag, 16);
    REQUIRE(f.d.write(0x1000b430, 4, 0x800) == 0);
    REQUIRE(f.d.write(0x1000b400, 4, 0x105) == 0);
    CHECK_FALSE(f.d.advance_ipu(f.d.time_fp8()));
    REQUIRE(f.d.write(0x1000b400, 4, 0) == 0);
    CHECK((f.read(0x1000e010) & 0x10) == 0);
  }
  IpuDeviceFixture f;
  f.source(0x1000, 16);
  REQUIRE(f.d.write(0x1000b400, 4, 0) == 0);
  REQUIRE(f.d.write(0x10002010, 4, 0x40000000) == 0);
  CHECK(f.read(0x1000b420) == 8);
  CHECK((f.read(0x1000e010) & 0x10) == 0);
}

TEST_CASE("IPU owner observes host stop before accepting new payload") {
  std::stop_source source;
  const auto token = source.get_token();
  IpuDeviceFixture f(&token);
  REQUIRE(f.d.write(0x1000b410, 4, 0x1000) == 0);
  REQUIRE(f.d.write(0x1000b420, 4, 16) == 0);
  source.request_stop();
  REQUIRE(f.d.write(0x1000b400, 4, 0x101) == 0);
  CHECK_FALSE(f.d.advance_ipu(f.d.time_fp8()));
  CHECK(f.ipu.input_space() == 128);
  unsigned __int128 status{};
  REQUIRE(f.d.read(0x1000e010, 4, status) == 0);
  CHECK((status & 0x10) == 0);
}

namespace {
unsigned reg(EeIpu &i, unsigned a) {
  unsigned __int128 v{};
  REQUIRE(i.read(a, 4, v) == 0);
  return v;
}
std::vector<std::byte> run(EeIpu &ipu, unsigned command,
                           std::span<const std::byte> in) {
  REQUIRE(ipu.write(0x10002000, 4, command) == 0);
  std::vector<std::byte> output;
  std::array<std::byte, 128> block{};
  unsigned at = 0;
  for (unsigned turns = 0; turns < 10000; ++turns) {
    if (at < in.size())
      at += ipu.input(in.subspan(at));
    auto n = ipu.output(block);
    output.insert(output.end(), block.begin(), block.begin() + n);
    ipu.step();
    if (!ipu.busy() && !ipu.output_size()) {
      CHECK(at == in.size());
      return output;
    }
  }
  FAIL("IPU did not finish controlled input");
  return output;
}
std::vector<std::byte> stream(std::string_view bits) {
  std::vector<std::byte> out((bits.size() + 127) / 128 * 16);
  for (unsigned i = 0; i < bits.size(); ++i)
    if (bits[i] == '1')
      out[i / 8] |= std::byte(1u << (7 - i % 8));
  return out;
}
} // namespace
TEST_CASE(
    "IPU integer CSC black white limited range and transparent threshold") {
  for (unsigned y : {0u, 16u, 235u, 255u}) {
    EeIpu ipu;
    std::array<std::byte, 384> raw;
    std::fill_n(raw.begin(), 256, std::byte(y));
    std::fill(raw.begin() + 256, raw.end(), std::byte(128));
    auto out = run(ipu, 0x70000001, raw);
    REQUIRE(out.size() == 1024);
    unsigned expected = y <= 16 ? 0 : 255;
    for (unsigned i = 0; i < 256; ++i) {
      CHECK(out[i * 4] == std::byte(expected));
      CHECK(out[i * 4 + 1] == std::byte(expected));
      CHECK(out[i * 4 + 2] == std::byte(expected));
      CHECK(out[i * 4 + 3] == std::byte(128));
    }
  }
  EeIpu ipu;
  REQUIRE(ipu.write(0x10002000, 4, 0x90200010) == 0);
  std::array<std::byte, 384> raw;
  std::fill_n(raw.begin(), 256, std::byte(16));
  std::fill(raw.begin() + 256, raw.end(), std::byte(128));
  auto out = run(ipu, 0x70000001, raw);
  CHECK(std::all_of(out.begin(), out.end(),
                    [](auto b) { return b == std::byte{}; }));
}
TEST_CASE(
    "IPU RGBA32 shares chroma across four distinct luma samples exactly") {
  const std::array<unsigned, 4> luma{0, 17, 100, 235};
  const std::array<unsigned, 4> cb{0, 255, 128, 127};
  const std::array<unsigned, 4> cr{255, 0, 128, 127};
  // Literal integer-CSC results, including negative odd shifts/saturation.
  const std::array<std::array<std::uint32_t, 4>, 4> expected{{
      {0x800000ca, 0x800000cb, 0x80002cff, 0x8000c9ff},
      {0x80ff3600, 0x80ff3700, 0x80ff9800, 0x80ffff33},
      {0x80000000, 0x80010101, 0x80626262, 0x80ffffff},
      {0x80000100, 0x80000200, 0x805f6260, 0x80fcfffd},
  }};
  std::array<std::byte, 384> raw{};
  for (unsigned cy = 0; cy < 8; ++cy)
    for (unsigned cx = 0; cx < 8; ++cx) {
      const auto sample = (cy * 8 + cx) & 3;
      raw[256 + cy * 8 + cx] = std::byte(cb[sample]);
      raw[320 + cy * 8 + cx] = std::byte(cr[sample]);
      for (unsigned dy = 0; dy < 2; ++dy)
        for (unsigned dx = 0; dx < 2; ++dx)
          raw[(cy * 2 + dy) * 16 + cx * 2 + dx] = std::byte(luma[dy * 2 + dx]);
    }
  // DTE has no effect on RGBA32. Repeat after a threshold change/reset so
  // neither cached parameters nor a narrow/PACK interpretation can hide it.
  for (unsigned command : {0x70000001u, 0x74000001u}) {
    EeIpu ipu;
    REQUIRE(ipu.write(0x10002000, 4, 0x90010001) == 0);
    REQUIRE(ipu.write(0x10002010, 4, 0x40000000) == 0);
    auto out = run(ipu, command, raw);
    REQUIRE(out.size() == 1024);
    for (unsigned y = 0; y < 16; ++y)
      for (unsigned x = 0; x < 16; ++x) {
        std::uint32_t actual{};
        std::memcpy(&actual, out.data() + (y * 16 + x) * 4, 4);
        CHECK(actual ==
              expected[((y / 2) * 8 + x / 2) & 3][(y & 1) * 2 + (x & 1)]);
      }
  }
}

TEST_CASE("IPU input FIFO keeps copied bytes across a wrapped publication") {
  EeIpu ipu;
  std::array<std::byte, 144> source;
  for (unsigned i = 0; i < source.size(); ++i)
    source[i] = std::byte(i);
  REQUIRE(ipu.input(std::span(source).first(80)) == 80);
  for (unsigned i = 0; i < 4; ++i)
    REQUIRE(ipu.write(0x10002000, 4, 0x40000020) == 0);
  CHECK(ipu.input_space() == 64);
  REQUIRE(ipu.input(std::span(source).subspan(80)) == 64);
  CHECK(ipu.input_space() == 0);
  source.fill(std::byte{0xee}); // The accepted bytes must already be owned.
  CHECK(ipu.input({}) == 0);
  for (unsigned i = 0; i < 32; ++i) {
    REQUIRE(ipu.write(0x10002000, 4, i ? 0x40000020 : 0x40000000) == 0);
    const unsigned first = 16 + i * 4;
    CHECK(reg(ipu, 0x10002000) == ((first << 24) | ((first + 1) << 16) |
                                   ((first + 2) << 8) | (first + 3)));
  }
  REQUIRE(ipu.write(0x10002000, 4, 0x40000020) == 0);
  CHECK(ipu.input_space() == 128);
  CHECK(ipu.busy()); // Empty FDEC waits rather than reading stale ring bytes.
}

TEST_CASE("IPU output and pending FIFO wrap preserve a varied drain sequence") {
  EeIpu ipu;
  std::array<std::byte, 1024> rgba{};
  for (unsigned i = 0; i < 256; ++i) {
    rgba[i * 4] = std::byte(i);
    rgba[i * 4 + 2] = std::byte(255 - i);
    rgba[i * 4 + 3] = std::byte{128};
  }
  REQUIRE(ipu.write(0x10002000, 4, 0x88000001) == 0);
  for (unsigned at = 0; at < rgba.size(); at += 128)
    REQUIRE(ipu.input(std::span(rgba).subspan(at, 128)) == 128);
  CHECK(ipu.output_size() == 128);
  CHECK(ipu.output({}) == 0);
  CHECK(ipu.output_size() == 128);
  std::array<std::byte, 512> result{};
  unsigned at{};
  for (unsigned n : {80u, 64u, 16u, 48u, 96u, 128u, 32u, 48u}) {
    REQUIRE(ipu.output(std::span(result).subspan(at, n)) == n);
    at += n;
  }
  CHECK(at == 512);
  for (unsigned i = 0; i < 256; ++i) {
    const unsigned actual = std::to_integer<unsigned>(result[i * 2]) |
                            (std::to_integer<unsigned>(result[i * 2 + 1]) << 8);
    CHECK(actual == ((i >> 3) | (((255 - i) >> 3) << 10)));
  }
  CHECK(ipu.output_size() == 0);
  CHECK_FALSE(ipu.busy());
  CHECK(ipu.take_interrupt());
  CHECK_FALSE(ipu.take_interrupt());
}
TEST_CASE(
    "IPU raw commands preserve bit offsets across fragmented FIFO input") {
  const std::array<std::uint32_t, 4> colors{0x800000ff, 0x8000ff00, 0x80ff0000,
                                            0x80ffffff};
  const std::array<std::uint16_t, 4> packed{0x001f, 0x03e0, 0x7c00, 0x7fff};
  const std::array<unsigned, 4> luma{0, 17, 100, 235};
  const std::array<std::uint32_t, 4> converted{0x80000000, 0x80010101,
                                               0x80626262, 0x80ffffff};
  constexpr std::array<unsigned, 6> fragments{16, 48, 32, 128, 16, 64};
  constexpr std::array<unsigned, 4> drains{16, 80, 48, 128};
  for (bool pack : {false, true})
    for (unsigned skip : {0u, 8u, 24u, 120u, 1u, 7u, 15u, 127u}) {
      CAPTURE(pack);
      CAPTURE(skip);
      std::vector<std::byte> raw(pack ? 1024 : 384, std::byte{128});
      for (unsigned i = 0; i < 256; ++i) {
        if (pack)
          std::memcpy(raw.data() + i * 4, &colors[i & 3], 4);
        else
          raw[i] = std::byte(luma[i & 3]);
      }
      std::string bits(skip, '1');
      for (auto byte : raw)
        for (int bit = 7; bit >= 0; --bit)
          bits += (std::to_integer<unsigned>(byte) & (1u << bit)) ? '1' : '0';
      auto bytes = stream(bits);
      EeIpu ipu;
      REQUIRE(ipu.write(0x10002000, 4, skip) == 0);
      CHECK(ipu.take_interrupt());
      REQUIRE(ipu.write(0x10002000, 4, pack ? 0x88000001 : 0x70000001) == 0);
      std::vector<std::byte> out;
      std::array<std::byte, 128> chunk{};
      unsigned at{};
      for (unsigned turn = 0; turn < 10000; ++turn) {
        if (at < bytes.size()) {
          const auto n = std::min<unsigned>(fragments[turn % fragments.size()],
                                            bytes.size() - at);
          at += ipu.input(std::span(bytes).subspan(at, n));
        }
        const auto n =
            ipu.output(std::span(chunk).first(drains[turn % drains.size()]));
        out.insert(out.end(), chunk.begin(), chunk.begin() + n);
        ipu.step();
        if (!ipu.busy() && !ipu.output_size())
          break;
      }
      REQUIRE(at == bytes.size());
      REQUIRE(out.size() == (pack ? 512 : 1024));
      CHECK_FALSE(ipu.busy());
      CHECK(ipu.macroblocks() == 1);
      CHECK((reg(ipu, 0x10002020) & 127) == skip);
      CHECK(reg(ipu, 0x10002030) == 0); // Padding must not become payload.
      CHECK(ipu.take_interrupt());
      CHECK_FALSE(ipu.take_interrupt());
      for (unsigned i = 0; i < 256; ++i) {
        std::uint32_t value{};
        std::memcpy(&value, out.data() + i * (pack ? 2 : 4), pack ? 2 : 4);
        CHECK(value == (pack ? packed[i & 3] : converted[i & 3]));
      }
    }
}
TEST_CASE("IPU PACK narrow dither and VQ equal-distance smallest index") {
  std::array<std::byte, 1024> pixels;
  for (unsigned i = 0; i < 256; ++i) {
    pixels[i * 4] = std::byte(255);
    pixels[i * 4 + 1] = pixels[i * 4 + 2] = std::byte(0);
    pixels[i * 4 + 3] = std::byte(64);
  }
  EeIpu ipu;
  auto narrow = run(ipu, 0x88000001, pixels);
  REQUIRE(narrow.size() == 512);
  for (unsigned i = 0; i < 256; ++i) {
    CHECK(narrow[i * 2] == std::byte(31));
    CHECK(narrow[i * 2 + 1] == std::byte(128));
  }
  auto indexed = run(ipu, 0x80000001, pixels);
  REQUIRE(indexed.size() == 128);
  CHECK(std::all_of(indexed.begin(), indexed.end(),
                    [](auto b) { return b == std::byte{}; }));
  auto dithered = run(ipu, 0x8c000001, pixels);
  REQUIRE(dithered.size() == 512);
  CHECK(dithered[0] == std::byte(31));
}
TEST_CASE("IPU VDEC literal values all tables and invalid symbols") {
  struct Row {
    unsigned ctrl, command, expected;
    const char *bits;
  };
  const Row rows[] = {{0x1000000, 0x30000000, 0x10001, "1"},
                      {0x1000000, 0x34000000, 0x10001, "1"},
                      {0x2000000, 0x34000000, 0x1000a, "1"},
                      {0x3000000, 0x34000000, 0x2000c, "10"},
                      {0, 0x38000000, 0x10000, "1"},
                      {0, 0x3c000000, 0x10000, "0"}};
  for (auto r : rows) {
    EeIpu ipu;
    REQUIRE(ipu.write(0x10002010, 4, r.ctrl) == 0);
    auto bytes = stream(r.bits);
    run(ipu, r.command, bytes);
    CHECK(reg(ipu, 0x10002000) == r.expected);
    CHECK((reg(ipu, 0x10002010) & 0x4000) == 0);
  }
  EeIpu ipu;
  auto bytes = stream("0000000000000000");
  run(ipu, 0x30000000, bytes);
  CHECK(((reg(ipu, 0x10002010) & 0x4000) != 0));
}
TEST_CASE(
    "IPU BDEC intra constant DC frame field and one byte VLC continuation") {
  // Four luma DC-size0=100; two chroma DC-size0=00, each followed by EOB10.
  auto bytes = stream("1001010010100101001000100010"
                      "0000"
                      "000000000000000000000001");
  for (unsigned field : {0u, 0x2000000u}) {
    EeIpu ipu;
    auto out = run(ipu, 0x2c010000 | field, bytes);
    REQUIRE(out.size() == 768);
    for (unsigned i = 0; i < 384; ++i) {
      CHECK(out[i * 2] == std::byte(128));
      CHECK(out[i * 2 + 1] == std::byte(0));
    }
  }
}
TEST_CASE("IPU IDEC combines macroblock decoding and integer CSC") {
  auto bytes = stream("1"
                      "1001010010100101001000100010"
                      "000"
                      "000000000000000000000001");
  for (bool sign : {false, true}) {
    EeIpu ipu;
    auto out = run(ipu, sign ? 0x12010000 : 0x10010000, bytes);
    REQUIRE(out.size() == 1024);
    const auto expected = sign ? std::byte{2} : std::byte{130};
    for (unsigned i = 0; i < 256; ++i) {
      CHECK(out[i * 4] == expected);
      CHECK(out[i * 4 + 1] == expected);
      CHECK(out[i * 4 + 2] == expected);
      CHECK(out[i * 4 + 3] == std::byte(128));
    }
    CHECK(((reg(ipu, 0x10002010) & 0x8000) != 0));
  }
}
TEST_CASE(
    "Movie toSPR source-chain preserves payload order and wraps scratchpad") {
  std::vector<std::uint8_t> ram(32 * 1024 * 1024);
  std::array<std::uint8_t, 16384> spr{};
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  view.scratchpad = spr.data();
  EeDevices d(view);
  const std::uint32_t ref[4]{0x30000002, 0x2000, 0, 0},
      end[4]{0x70000001, 0, 0, 0};
  std::memcpy(ram.data() + 0x1000, ref, 16);
  std::memcpy(ram.data() + 0x1010, end, 16);
  for (unsigned i = 0; i < 32; ++i)
    ram[0x2000 + i] = i + 1;
  for (unsigned i = 0; i < 16; ++i)
    ram[0x1020 + i] = 0x80 + i;
  REQUIRE(d.write(0x1000d480, 4, 0x3ff0) == 0);
  REQUIRE(d.write(0x1000d430, 4, 0x1000) == 0);
  REQUIRE(d.write(0x1000d400, 4, 0x105) == 0);
  for (unsigned i = 0; i < 16; ++i) {
    CHECK(spr[0x3ff0 + i] == i + 1);
    CHECK(spr[i] == i + 17);
    CHECK(spr[16 + i] == 0x80 + i);
  }
  unsigned __int128 v{};
  REQUIRE(d.read(0x1000d400, 4, v) == 0);
  CHECK((v & 0x100) == 0);
}

TEST_CASE(
    "IPU STADR gates REFS GIF drain without capturing the blocked suffix") {
  std::vector<std::uint8_t> ram(32 * 1024 * 1024);
  ReEmotionMemoryViewV1 view{};
  view.ram = ram.data();
  std::vector<std::byte> received;
  EeDevices d(view, {&received, [](void *p, std::span<const std::byte> b) {
                       auto &v = *static_cast<std::vector<std::byte> *>(p);
                       v.insert(v.end(), b.begin(), b.end());
                       return true;
                     }});
  const std::uint32_t refs[4]{0x40000002, 0x2000, 0, 0},
      end[4]{0x70000000, 0, 0, 0};
  std::memcpy(ram.data() + 0x1000, refs, 16);
  std::memcpy(ram.data() + 0x1010, end, 16);
  // Two complete empty EOP GIF packets.
  ram[0x2001] = ram[0x2011] = 0x80;
  REQUIRE(d.write(0x1000e000, 4, 0xb1) == 0);
  REQUIRE(d.write(0x1000e060, 4, 0x2010) == 0);
  REQUIRE(d.write(0x1000a030, 4, 0x1000) == 0);
  REQUIRE(d.write(0x1000a000, 4, 0x105) == 0);
  CHECK(received.size() == 16);
  unsigned __int128 v{};
  REQUIRE(d.read(0x1000a020, 4, v) == 0);
  CHECK(v == 1);
  ram[0x2010] =
      0; // The blocked suffix remains guest-owned until STADR permits it.
  REQUIRE(d.write(0x1000e060, 4, 0x2020) == 0);
  CHECK(received.size() == 32);
  REQUIRE(d.read(0x1000a000, 4, v) == 0);
  CHECK((v & 0x100) == 0);
}

TEST_CASE("IPU MPEG escape levels and nonlinear quantization have literal "
          "residuals") {
  for (bool mpeg1 : {false, true}) {
    EeIpu ipu;
    REQUIRE(ipu.write(0x10002010, 4, mpeg1 ? 0x800000 : 0) == 0);
    const auto bits = mpeg1 ? std::string("1010"
                                          "000001"
                                          "000000"
                                          "00001000"
                                          "10"
                                          "000000"
                                          "000000000000000000000001")
                            : std::string("1010"
                                          "000001"
                                          "000000"
                                          "000000001000"
                                          "10"
                                          "00"
                                          "000000000000000000000001");
    auto out = run(ipu, 0x20010000, stream(bits));
    REQUIRE(out.size() == 768);
    for (unsigned y = 0; y < 16; ++y)
      for (unsigned x = 0; x < 16; ++x) {
        const unsigned at = (y * 16 + x) * 2;
        CHECK(out[at] == std::byte(y < 8 && x < 8 ? 2 : 0));
        CHECK(out[at + 1] == std::byte{});
      }
  }
  EeIpu ipu;
  REQUIRE(ipu.write(0x10002010, 4, 0x400000) == 0);
  // CBP32, first non-intra coefficient+1, nonlinear QSC8=8 =>11 => DC1.
  auto out = run(ipu, 0x20080000,
                 stream("10101010"
                        "000000000000000000000001"));
  REQUIRE(out.size() == 768);
  CHECK(out[0] == std::byte(1));
  CHECK(out[1] == std::byte{});
}
TEST_CASE(
    "IPU DC predictors distinguish frame field alternate VLC and precision") {
  for (unsigned field : {0u, 0x2000000u}) {
    EeIpu ipu;
    auto out = run(ipu, 0x2c010000 | field,
                   stream("00110"
                          "00110"
                          "00110"
                          "00110"
                          "01110"
                          "01110"
                          "00"
                          "000000000000000000000001"));
    REQUIRE(out.size() == 768);
    for (unsigned y = 0; y < 16; ++y)
      for (unsigned x = 0; x < 16; ++x) {
        const unsigned b = field ? (y & 1) * 2 + x / 8 : (y / 8) * 2 + x / 8;
        CHECK(out[(y * 16 + x) * 2] == std::byte(129 + b));
      }
    for (unsigned i = 256; i < 384; ++i)
      CHECK(out[i * 2] == std::byte(129));
  }
  for (unsigned precision : {0u, 1u, 2u}) {
    EeIpu ipu;
    REQUIRE(ipu.write(0x10002010, 4, 0x200000 | (precision << 16)) == 0);
    auto out = run(ipu, 0x2c010000,
                   stream("1000110"
                          "1000110"
                          "1000110"
                          "1000110"
                          "000110"
                          "000110"
                          "000000000000000000000001"));
    REQUIRE(out.size() == 768);
    for (unsigned i = 0; i < 384; ++i) {
      CHECK(out[i * 2] == std::byte(128));
      CHECK(out[i * 2 + 1] == std::byte{});
    }
  }
}
TEST_CASE("IPU split sixteen-byte input preserves a long coefficient state") {
  auto bits = std::string{};
  for (unsigned b = 0; b < 6; ++b) {
    bits += b < 4 ? "100" : "00";
    for (unsigned c = 0; c < 63; ++c)
      bits += "110"; // Table0 run0 level+1.
    bits += "10";
  }
  bits.append((8 - bits.size() % 8) % 8, '0');
  bits += "000000000000000000000001";
  const auto input = stream(bits);
  EeIpu whole, split;
  auto expected = run(whole, 0x2c010000, input);
  REQUIRE(split.write(0x10002000, 4, 0x2c010000) == 0);
  std::vector<std::byte> actual;
  unsigned at = 0;
  for (unsigned turn = 0; turn < 10000; ++turn) {
    auto count = split.macroblocks();
    if (at < input.size())
      at += split.input(std::span(input).subspan(
          at, std::min<unsigned>(16, input.size() - at)));
    CHECK(split.macroblocks() - count <= 1);
    std::array<std::byte, 16> bytes;
    count = split.macroblocks();
    auto n = split.output(bytes);
    CHECK(split.macroblocks() - count <= 1);
    actual.insert(actual.end(), bytes.begin(), bytes.begin() + n);
    if (!split.busy() && !split.output_size())
      break;
  }
  CHECK(at == input.size());
  CHECK(actual == expected);
  CHECK_FALSE(split.busy());
}

TEST_CASE("IPU non-DC inverse cosine basis has literal signed residuals") {
  EeIpu ipu;
  auto out = run(ipu, 0x20010000,
                 stream("1010"
                        "000001"
                        "000001"
                        "000000001000"
                        "10"
                        "00"
                        "000000000000000000000001"));
  REQUIRE(out.size() == 768);
  constexpr std::int16_t row[] = {3, 2, 2, 1, -1, -2, -2, -3};
  for (unsigned y = 0; y < 16; ++y)
    for (unsigned x = 0; x < 16; ++x) {
      std::int16_t value{};
      std::memcpy(&value, out.data() + 2 * (y * 16 + x), 2);
      CHECK(value == (y < 8 && x < 8 ? row[x] : 0));
    }
  for (unsigned i = 512; i < 768; ++i)
    CHECK(out[i] == std::byte{});
}

namespace {
// Project implementation: separable inverse DCT from its defining cosine sum.
// C[u][x] = round(16384 * alpha(u)/2 * cos((2*x+1)*u*pi/16)).
constexpr int cosine[8][8] = {
    {5793, 5793, 5793, 5793, 5793, 5793, 5793, 5793},
    {8035, 6811, 4551, 1598, -1598, -4551, -6811, -8035},
    {7568, 3135, -3135, -7568, -7568, -3135, 3135, 7568},
    {6811, -1598, -8035, -4551, 4551, 8035, 1598, -6811},
    {5793, -5793, -5793, 5793, 5793, -5793, -5793, 5793},
    {4551, -8035, 1598, 6811, -6811, -1598, 8035, -4551},
    {3135, -7568, 7568, -3135, -3135, 7568, -7568, 3135},
    {1598, -4551, 6811, -8035, 8035, -6811, 4551, -1598},
};
void matrix_idct_oracle(std::array<std::int16_t, 64> &b) {
  if (std::all_of(b.begin() + 1, b.end(), [](auto v) { return v == 0; })) {
    b.fill((int(b[0]) + 4) >> 3);
    return;
  }
  std::int64_t t[64];
  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x) {
      std::int64_t v = 0;
      for (unsigned u = 0; u < 8; ++u)
        v += std::int64_t(cosine[u][x]) * b[y * 8 + u];
      t[y * 8 + x] = v;
    }
  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x) {
      std::int64_t v = 0;
      for (unsigned u = 0; u < 8; ++u)
        v += std::int64_t(cosine[u][y]) * t[u * 8 + x];
      b[y * 8 + x] =
          std::clamp<std::int64_t>((v + (1LL << 27)) >> 28, -32768, 32767);
    }
}
} // namespace

TEST_CASE(
    "IPU integer IDCT factorization matches the original matrix exactly") {
  auto verify = [](const std::array<std::int16_t, 64> &input) {
    auto expected = input, actual = input;
    matrix_idct_oracle(expected);
    detail::ipu_idct(actual);
    CHECK(actual == expected);
  };
  const std::array<std::int16_t, 19> extremes{
      -32768, -32767, -2049, -1024, -33, -9,   -8,   -7,    -1,   0,
      1,      7,      8,     9,     33,  1024, 2048, 32766, 32767};
  for (unsigned coefficient = 0; coefficient < 64; ++coefficient)
    for (auto value : extremes) {
      CAPTURE(coefficient);
      CAPTURE(value);
      std::array<std::int16_t, 64> block{};
      block[coefficient] = value;
      verify(block);
    }
  std::uint32_t state = 0x13579bdf;
  for (unsigned trial = 0; trial < 2048; ++trial) {
    CAPTURE(trial);
    std::array<std::int16_t, 64> block;
    for (auto &value : block) {
      state ^= state << 13;
      state ^= state >> 17;
      state ^= state << 5;
      value = trial % 3 == 0 ? static_cast<std::int16_t>(state)
              : trial % 3 == 1
                  ? extremes[state % extremes.size()]
                  : static_cast<std::int16_t>((state & 1023) - 512);
    }
    verify(block);
  }
  // Dense extrema also exercise wide column sums and final saturation.
  for (auto value : extremes) {
    std::array<std::int16_t, 64> block;
    block.fill(value);
    verify(block);
    for (unsigned i = 0; i < block.size(); ++i)
      block[i] = i & 1 ? value : std::int16_t(~value);
    verify(block);
  }
  // Coefficient signs aligned to each 2D basis reach the largest row/column
  // sums, including column additions that require widening before addition.
  for (unsigned x = 0; x < 8; ++x)
    for (unsigned y = 0; y < 8; ++y)
      for (bool negative : {false, true}) {
        std::array<std::int16_t, 64> block;
        for (unsigned v = 0; v < 8; ++v)
          for (unsigned u = 0; u < 8; ++u) {
            const bool sign = (cosine[u][x] < 0) != (cosine[v][y] < 0);
            block[v * 8 + u] = sign != negative ? -32768 : 32767;
          }
        verify(block);
      }
}
