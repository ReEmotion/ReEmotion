#include "compiler_fixture.hpp"
#include "machine_test_entry.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/fixed_address.h"
#include "reemotion/runtime/vu_macro.hpp"
#include "serial_state.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <iterator>
#if defined(__x86_64__)
#include <xmmintrin.h>
#endif
#ifdef REEMOTION_TEST_NATIVE_SERIAL
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/aot/vu_lowering.hpp"
#endif
using namespace reemotion;
namespace {
std::vector<std::byte> bytes(const char *variable) {
  const auto *path = std::getenv(variable);
  REQUIRE_MESSAGE(path, variable);
  std::ifstream input(path, std::ios::binary);
  REQUIRE(input.good());
  const std::vector<char> chars{std::istreambuf_iterator<char>(input), {}};
  std::vector<std::byte> result(chars.size());
  std::memcpy(result.data(), chars.data(), chars.size());
  return result;
}
std::string expected(const char *variable) {
  const auto *path = std::getenv(variable);
  REQUIRE(path);
  std::ifstream input(path);
  REQUIRE(input.good());
  std::string output, line;
  while (std::getline(input, line))
    output += line + "\r\n";
  return output;
}
struct Device {
  std::array<std::uint8_t, 4096> micro{}, data{};
  runtime::detail::SerialMemory device;
  Device() {
    device.view.vu0_micro = micro.data();
    device.view.vu0_data = data.data();
  }
  void pair(unsigned pc, std::uint32_t lower, std::uint32_t upper = 0x2ff) {
    for (unsigned i = 0; i < 4; ++i) {
      micro[pc + i] = lower >> (8 * i);
      micro[pc + 4 + i] = upper >> (8 * i);
    }
  }
};
} // namespace
TEST_CASE(
    "VU macros share arithmetic and stores without advancing micro control") {
  Device f;
  auto &s = f.device.vu_state;
  s.micro_pc = 16;
  s.end_pending = 2;
  const std::array<std::uint32_t, 4> a{0x40c00000, 0xc0000000, 0, 0x3f800000};
  const std::array<std::uint32_t, 4> b{0x3f800000, 0x40800000, 0, 0xbf800000};
  std::copy(a.begin(), a.end(), s.vf[1]);
  std::copy(b.begin(), b.end(), s.vf[2]);
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 1, 1, 1, 2, 10) == 0);
  CHECK(s.vf[1][0] == 0x40a00000);
  CHECK(s.vf[1][1] == a[1]);
  CHECK(s.vf[1][2] == 0);
  CHECK(s.vf[1][3] == a[3]);
  CHECK(s.mac == 2);
  CHECK(s.status == 0x41);
  CHECK(s.flag_count == 0);
  CHECK(s.micro_pc == 16);
  CHECK(s.end_pending == 2);
  s.vi[1] = 0xffff;
  s.vi[2] = 1;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 2, 1, 1, 2, 0) == 0);
  CHECK(s.vi[1] == 0);
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 2, 0, 2, 2, 0) == 0);
  CHECK(s.vi[0] == 0);
  std::fill(f.data.begin(), f.data.end(), 0xaa);
  s.vi[4] = 255;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 3, 1, 4, 0, 10) == 0);
  CHECK(s.vi[4] == 256);
  CHECK(f.data[4080] == 0);
  CHECK(f.data[4083] == 0x40);
  CHECK(f.data[4084] == 0xaa);
  CHECK(f.data[4088] == 0);
  CHECK(f.data[4092] == 0xaa);
  s.vi[5] = 0xffff;
  s.vi[6] = 254;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 4, 5, 6, 0, 9) == 0);
  CHECK(f.data[4064] == 255);
  CHECK(f.data[4066] == 0);
  CHECK(f.data[4068] == 0xaa);
  CHECK(f.data[4076] == 255);
  s.vi[4] = 0xffff;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 3, 0, 4, 0, 0) == 0);
  CHECK(s.vi[4] == 0);
  CHECK(s.micro_pc == 16);
  CHECK(s.end_pending == 2);
  CHECK(s.vi_history_count == 0);
}
TEST_CASE("VU macro rejection leaves device state and memory unchanged") {
  for (unsigned failure : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u}) {
    Device f;
    auto &s = f.device.vu_state;
    s.micro_pc = 16;
    s.end_pending = 2;
    s.vi[1] = 0x400;
    unsigned opcode = 3, dest = 1, source = 1, target = 0, mask = 15;
    if (failure == 1)
      opcode = 99;
    if (failure == 2)
      dest = 32;
    if (failure == 3)
      target = 1;
    if (failure == 4)
      mask = 16;
    if (failure == 5) {
      opcode = 2;
      mask = 1;
    }
    if (failure == 6)
      f.device.vu_busy = true;
    if (failure == 7)
      f.device.vu_failed = true;
    if (failure == 8) {
      s.q_pending = 1;
      s.q_ready = 1;
    }
    if (failure == 9)
      s.end_pending = 1;
    if (failure == 10) {
      s.end_pending = 0;
      s.branch_pending = 1;
      s.branch_pc = 8;
      s.branch_target = 24;
    }
    if (failure == 11) {
      s.flag_count = 1;
      s.flag_pending[0][3] = 1;
      s.flag_pending[0][4] = 3;
    }
    const auto before = s;
    const auto memory = f.data;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, opcode, dest, source, target,
                                 mask) != 0);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(f.data == memory);
  }
  ReEmotionVuStateV7 s{};
  std::array<std::byte, 4096> data{};
  CHECK_FALSE(runtime::execute_vu0_macro(std::span(data).first(4095), s, 1, 0,
                                         0, 0, 15));
  struct Overlap {
    ReEmotionVuStateV7 state{};
    std::byte tail[4096 - sizeof(ReEmotionVuStateV7)]{};
  } storage;
  static_assert(sizeof(storage) == 4096);
  auto overlapping =
      runtime::execute_vu0_macro(std::as_writable_bytes(std::span(&storage, 1)),
                                 storage.state, 1, 0, 0, 0, 15);
  REQUIRE_FALSE(overlapping);
  CHECK(overlapping.error().kind == runtime::VuMacroErrorKind::invalid_memory);
}
TEST_CASE("ACC macro effects preserve inactive lanes and capture sources") {
  const std::array<std::uint32_t, 4> lhs{0x40c00000, 0xc0000000, 0, 0x3f800000};
  const std::array<std::uint32_t, 4> rhs{0x3f800000, 0x40800000, 0, 0xbf800000};
  const std::array<std::uint32_t, 4> acc{0x40c00000, 0xc1000000, 0, 0xbf800000};
  struct Case {
    unsigned kind;
    std::array<std::uint32_t, 4> expected;
    unsigned mac, status;
  };
  for (const auto &test :
       {Case{12, {0x41400000, 0xc1800000, 0, 0xc0000000}, 0x52, 0xc3},
        Case{13, {0, 0, 0, 0}, 15, 0xc1},
        Case{14, {0x40e00000, 0x40000000, 0, 0}, 3, 0x41},
        Case{15, {0x40a00000, 0xc0c00000, 0, 0x40000000}, 0x42, 0xc3},
        Case{16, {0x40c00000, 0xc1000000, 0, 0xbf800000}, 0x52, 0xc3},
        Case{17, {0x41400000, 0xc1800000, 0, 0xc0000000}, 0x52, 0xc3},
        Case{18, {0, 0, 0, 0}, 15, 0xc1}}) {
    for (unsigned mask : {0u, 9u, 15u}) {
      Device f;
      auto &s = f.device.vu_state;
      s.micro_pc = 16;
      s.end_pending = 2;
      std::copy(lhs.begin(), lhs.end(), s.vf[1]);
      std::copy(rhs.begin(), rhs.end(), s.vf[2]);
      std::copy(acc.begin(), acc.end(), s.acc);
      const bool writes_acc = test.kind >= 14;
      const auto memory = f.data;
      REQUIRE(reemotion_vu0_macro_v1(&f.device.view, test.kind,
                                     writes_acc ? 0 : 1, 1, 2, mask) == 0);
      for (unsigned lane = 0; lane < 4; ++lane) {
        CHECK(s.acc[lane] == (writes_acc && (mask & (8u >> lane))
                                  ? test.expected[lane]
                                  : acc[lane]));
        CHECK(s.vf[1][lane] == (!writes_acc && (mask & (8u >> lane))
                                    ? test.expected[lane]
                                    : lhs[lane]));
      }
      if (mask == 15) {
        CHECK(s.mac == test.mac);
        CHECK(s.status == test.status);
      }
      CHECK(s.flag_count == 0);
      CHECK(s.micro_pc == 16);
      CHECK(s.end_pending == 2);
      CHECK(f.data == memory);
      if (writes_acc) {
        const auto before = s;
        CHECK(reemotion_vu0_macro_v1(&f.device.view, test.kind, 1, 1, 2,
                                     mask) == 3);
        CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
      }
    }
  }
  Device f;
  auto &s = f.device.vu_state;
  s.vf[1][0] = s.vf[2][0] = 0x3f800001;
  s.acc[0] = 0xbf800002;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 12, 3, 1, 2, 8) == 0);
  CHECK(s.vf[3][0] == 0); // Separately rounded product; FMA gives a residual.
  CHECK(s.acc[0] == 0xbf800002);
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 12, 0, 1, 2, 8) == 0);
  CHECK(s.vf[0][0] == 0);
  CHECK(s.vf[0][3] == 0x3f800000);
}

TEST_CASE("Broadcast macros capture one target lane before masked overlap") {
  const std::array<std::uint32_t, 4> lhs{0x3f800000, 0x40000000, 0x40400000,
                                         0x40800000};
  const std::array<std::uint32_t, 4> rhs{0x40000000, 0x40800000, 0x41000000,
                                         0x41800000};
  const std::array<std::uint32_t, 4> acc{0x40000000, 0x41000000, 0x41c00000,
                                         0x42800000};
  struct Case {
    unsigned kind;
    std::array<std::array<std::uint32_t, 4>, 4> result;
  };
  const Case cases[]{
      {5,
       {{{0x40400000, 0x40800000, 0x40a00000, 0x40c00000},
         {0x40a00000, 0x40c00000, 0x40e00000, 0x41000000},
         {0x41100000, 0x41200000, 0x41300000, 0x41400000},
         {0x41880000, 0x41900000, 0x41980000, 0x41a00000}}}},
      {1,
       {{{0xbf800000, 0x00000000, 0x3f800000, 0x40000000},
         {0xc0400000, 0xc0000000, 0xbf800000, 0x00000000},
         {0xc0e00000, 0xc0c00000, 0xc0a00000, 0xc0800000},
         {0xc1700000, 0xc1600000, 0xc1500000, 0xc1400000}}}},
      {12,
       {{{0x40800000, 0x41400000, 0x41f00000, 0x42900000},
         {0x40c00000, 0x41800000, 0x42100000, 0x42a00000},
         {0x41200000, 0x41c00000, 0x42400000, 0x42c00000},
         {0x41900000, 0x42200000, 0x42900000, 0x43000000}}}},
      {13,
       {{{0x00000000, 0x40800000, 0x41900000, 0x42600000},
         {0xc0000000, 0x00000000, 0x41400000, 0x42400000},
         {0xc0c00000, 0xc1000000, 0x00000000, 0x42000000},
         {0xc1600000, 0xc1c00000, 0xc1c00000, 0x00000000}}}},
      {7,
       {{{0x40000000, 0x40000000, 0x40400000, 0x40800000},
         {0x40800000, 0x40800000, 0x40800000, 0x40800000},
         {0x41000000, 0x41000000, 0x41000000, 0x41000000},
         {0x41800000, 0x41800000, 0x41800000, 0x41800000}}}},
      {8,
       {{{0x3f800000, 0x40000000, 0x40000000, 0x40000000},
         {0x3f800000, 0x40000000, 0x40400000, 0x40800000},
         {0x3f800000, 0x40000000, 0x40400000, 0x40800000},
         {0x3f800000, 0x40000000, 0x40400000, 0x40800000}}}},
      {6,
       {{{0x40000000, 0x40800000, 0x40c00000, 0x41000000},
         {0x40800000, 0x41000000, 0x41400000, 0x41800000},
         {0x41000000, 0x41800000, 0x41c00000, 0x42000000},
         {0x41800000, 0x42000000, 0x42400000, 0x42800000}}}},
      {14,
       {{{0x40400000, 0x40800000, 0x40a00000, 0x40c00000},
         {0x40a00000, 0x40c00000, 0x40e00000, 0x41000000},
         {0x41100000, 0x41200000, 0x41300000, 0x41400000},
         {0x41880000, 0x41900000, 0x41980000, 0x41a00000}}}},
      {15,
       {{{0xbf800000, 0x00000000, 0x3f800000, 0x40000000},
         {0xc0400000, 0xc0000000, 0xbf800000, 0x00000000},
         {0xc0e00000, 0xc0c00000, 0xc0a00000, 0xc0800000},
         {0xc1700000, 0xc1600000, 0xc1500000, 0xc1400000}}}},
      {17,
       {{{0x40800000, 0x41400000, 0x41f00000, 0x42900000},
         {0x40c00000, 0x41800000, 0x42100000, 0x42a00000},
         {0x41200000, 0x41c00000, 0x42400000, 0x42c00000},
         {0x41900000, 0x42200000, 0x42900000, 0x43000000}}}},
      {18,
       {{{0x00000000, 0x40800000, 0x41900000, 0x42600000},
         {0xc0000000, 0x00000000, 0x41400000, 0x42400000},
         {0xc0c00000, 0xc1000000, 0x00000000, 0x42000000},
         {0xc1600000, 0xc1c00000, 0xc1c00000, 0x00000000}}}},
      {16,
       {{{0x40000000, 0x40800000, 0x40c00000, 0x41000000},
         {0x40800000, 0x41000000, 0x41400000, 0x41800000},
         {0x41000000, 0x41800000, 0x41c00000, 0x42000000},
         {0x41800000, 0x42000000, 0x42400000, 0x42800000}}}},
  };
  for (const auto &test : cases)
    for (unsigned component = 0; component < 4; ++component)
      for (unsigned mask : {0u, 5u, 10u, 15u}) {
        Device f;
        auto &s = f.device.vu_state;
        s.micro_pc = 16;
        s.end_pending = 2;
        s.mac = 0x1234;
        s.status = 0xabc;
        std::copy(lhs.begin(), lhs.end(), s.vf[1]);
        std::copy(rhs.begin(), rhs.end(), s.vf[2]);
        std::copy(acc.begin(), acc.end(), s.acc);
        const auto memory = f.data;
        const bool writes_acc = test.kind >= 14;
        const auto kind = test.kind | ((component + 1) << 8);
        REQUIRE(reemotion_vu0_macro_v1(&f.device.view, kind, writes_acc ? 0 : 2,
                                       1, 2, mask) == 0);
        for (unsigned lane = 0; lane < 4; ++lane) {
          CHECK(s.vf[2][lane] == (!writes_acc && (mask & (8u >> lane))
                                      ? test.result[component][lane]
                                      : rhs[lane]));
          CHECK(s.acc[lane] == (writes_acc && (mask & (8u >> lane))
                                    ? test.result[component][lane]
                                    : acc[lane]));
          CHECK(s.vf[1][lane] == lhs[lane]);
        }
        if (test.kind == 7 || test.kind == 8) {
          CHECK(s.mac == 0x1234);
          CHECK(s.status == 0xabc);
        }
        CHECK(s.flag_count == 0);
        CHECK(s.micro_pc == 16);
        CHECK(s.end_pending == 2);
        CHECK(f.data == memory);
      }
  for (unsigned kind : {0x701u, 0x8005u, 0x102u, 0x103u, 0x104u, 0x109u}) {
    Device f;
    const auto before = f.device.vu_state;
    const auto data = f.data;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, kind, 1, 1, 0, 0) == 3);
    CHECK(std::memcmp(&f.device.vu_state, &before, sizeof(before)) == 0);
    CHECK(f.data == data);
  }
  Device f;
  auto &s = f.device.vu_state;
  s.vf[1][0] = 0x7f800000;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 0x105, 1, 1, 0, 8) == 0);
  CHECK(s.vf[1][0] ==
        0x7f7fffff); // Arithmetic saturation even with VF00.x zero.
  s.vf[1][0] = 0xff800001;
  s.vf[2][1] = 0x7f800001;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 0x207, 2, 1, 2, 8) == 0);
  CHECK(s.vf[2][0] == 0x7f800001); // MAX preserves selected raw bits.
}

TEST_CASE("I/Q macros read shared scalars and preserve masked state") {
  struct Case {
    unsigned kind;
    std::array<std::uint32_t, 4> result;
  };
  // fs=[1,2,3,4], I=Q=2, ACC=[2,8,24,64]. All expectations are literal.
  const Case cases[]{
      {5, {0x40400000, 0x40800000, 0x40a00000, 0x40c00000}},
      {1, {0xbf800000, 0, 0x3f800000, 0x40000000}},
      {6, {0x40000000, 0x40800000, 0x40c00000, 0x41000000}},
      {7, {0x40000000, 0x40000000, 0x40400000, 0x40800000}},
      {8, {0x3f800000, 0x40000000, 0x40000000, 0x40000000}},
      {12, {0x40800000, 0x41400000, 0x41f00000, 0x42900000}},
      {13, {0, 0x40800000, 0x41900000, 0x42600000}},
      {14, {0x40400000, 0x40800000, 0x40a00000, 0x40c00000}},
      {15, {0xbf800000, 0, 0x3f800000, 0x40000000}},
      {16, {0x40000000, 0x40800000, 0x40c00000, 0x41000000}},
      {17, {0x40800000, 0x41400000, 0x41f00000, 0x42900000}},
      {18, {0, 0x40800000, 0x41900000, 0x42600000}},
  };
  for (auto test : cases)
    for (unsigned selector : {5u, 6u}) {
      if (selector == 6 && (test.kind == 7 || test.kind == 8))
        continue;
      for (unsigned mask : {0u, 5u, 10u, 15u})
        for (unsigned destination : {0u, 1u}) {
          const bool acc = test.kind >= 14;
          if (acc && destination)
            continue;
          Device f;
          auto &s = f.device.vu_state;
          const std::array<std::uint32_t, 4> src{0x3f800000, 0x40000000,
                                                 0x40400000, 0x40800000};
          const std::array<std::uint32_t, 4> initial_acc{
              0x40000000, 0x41000000, 0x41c00000, 0x42800000};
          std::copy(src.begin(), src.end(), s.vf[1]);
          std::copy(initial_acc.begin(), initial_acc.end(), s.acc);
          s.scalar_i = s.scalar_q = 0x40000000;
          s.micro_pc = 16;
          s.end_pending = 2;
          s.mac = 0x1234;
          s.status = 0xabc;
          const auto memory = f.data;
          REQUIRE(reemotion_vu0_macro_v1(&f.device.view,
                                         test.kind | (selector << 8),
                                         destination, 1, 0, mask) == 0);
          for (unsigned lane = 0; lane < 4; ++lane) {
            CHECK(s.vf[1][lane] == (!acc && destination && (mask & (8u >> lane))
                                        ? test.result[lane]
                                        : src[lane]));
            CHECK(s.acc[lane] == (acc && (mask & (8u >> lane))
                                      ? test.result[lane]
                                      : initial_acc[lane]));
          }
          CHECK(s.vf[0][3] == 0x3f800000);
          CHECK(s.scalar_i == 0x40000000);
          CHECK(s.scalar_q == 0x40000000);
          CHECK(s.micro_pc == 16);
          CHECK(s.end_pending == 2);
          CHECK(s.flag_count == 0);
          CHECK(f.data == memory);
          if (test.kind == 7 || test.kind == 8) {
            CHECK(s.mac == 0x1234);
            CHECK(s.status == 0xabc);
          }
        }
    }
  for (unsigned kind :
       {0x705u, 0x605u, 0x607u, 0x608u, 0x502u, 0x503u, 0x504u}) {
    Device f;
    const auto before = f.device.vu_state;
    const auto data = f.data;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, kind, 1, 1, 1, 15) == 3);
    CHECK(std::memcmp(&f.device.vu_state, &before, sizeof(before)) == 0);
    CHECK(f.data == data);
  }
  Device f;
  auto &s = f.device.vu_state;
  s.scalar_i = 0x7f800001;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 0x505, 1, 0, 0, 8) == 0);
  CHECK(s.vf[1][0] == 0x7f7fffff);
  s.scalar_q = 0xff800001;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 0x605, 1, 0, 0, 8) == 0);
  CHECK(s.vf[1][0] == 0xff7fffff);
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 0x507, 1, 0, 0, 8) == 0);
  CHECK(s.vf[1][0] == 0x7f800001); // MAXi selects raw I, without normalization.
}

TEST_CASE(
    "EE Q producers publish exceptional results and preserve device data") {
  struct Literal {
    unsigned kind, a, b, result, flags;
  };
  const Literal cases[]{{19, 0x40c00000, 0x40000000, 0x40400000, 0},
                        {19, 0x3f800000, 0, 0x7f7fffff, 0x20},
                        {19, 0xbf800000, 0, 0xff7fffff, 0x20},
                        {19, 0, 0x80000000, 0xff7fffff, 0x10},
                        {19, 1, 0x80000001, 0xff7fffff, 0x10},
                        {19, 0x7f800001, 0x3f800000, 0x7f7fffff, 0},
                        {20, 0, 0xc0800000, 0x40000000, 0x10},
                        {20, 0, 0x80000000, 0, 0},
                        {21, 0x41000000, 0x41800000, 0x40000000, 0},
                        {21, 0x41000000, 0xc1800000, 0x40000000, 0x10},
                        {21, 0x3f800000, 0x80000000, 0xff7fffff, 0x20},
                        {21, 0, 0x80000000, 0x80000000, 0x30}};
  for (const auto &test : cases)
    for (unsigned fsf = 0; fsf < 4; ++fsf)
      for (unsigned ftf = 0; ftf < 4; ++ftf) {
        Device f;
        auto &s = f.device.vu_state;
        s.micro_pc = 16;
        s.end_pending = 2;
        s.scalar_i = 0xabcdef01;
        s.scalar_q = 0x12345678;
        s.status = 0x455;
        s.mac = 0x1234;
        s.vf[1][fsf] = test.a;
        s.vf[2][ftf] = test.b;
        auto expected = s;
        expected.scalar_q = test.result;
        expected.status = (0x455 & ~0x30u) | test.flags | (test.flags << 6);
        const auto memory = f.data, micro = f.micro;
        REQUIRE(reemotion_vu0_macro_v1(&f.device.view, test.kind,
                                       test.kind == 20 ? 0 : fsf,
                                       test.kind == 20 ? 0 : 1, 2, ftf) == 0);
        CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
        CHECK(f.data == memory);
        CHECK(f.micro == micro);
        const auto completed = s;
        REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 22, 0, 0, 0, 0) == 0);
        CHECK(std::memcmp(&s, &completed, sizeof(s)) == 0);
      }
}

TEST_CASE("Q macro waits drain prior results and honor constant VF lanes") {
  for (unsigned kind : {19u, 20u, 21u, 22u}) {
    Device f;
    auto &s = f.device.vu_state;
    s.scalar_q = 0xdeadbeef;
    s.q_ready = 12;
    s.q_pending = 0x40400000;
    s.q_flags = 0x20;
    s.vf_ready[1][0] = 3;
    s.vf[1][0] = 0x40c00000;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, kind, 0,
                                   kind == 20 || kind == 22 ? 0 : 1, 0,
                                   kind == 22 ? 0 : 3) == 0);
    CHECK(s.scalar_q == (kind == 19   ? 0x40c00000
                         : kind == 20 ? 0x3f800000
                         : kind == 21 ? 0x40c00000
                                      : 0x40400000));
    CHECK((s.status & 0xc30) == (kind == 22 ? 0x820 : 0x800));
    CHECK(s.q_ready == 0);
    CHECK(s.q_pending == 0);
    CHECK(s.q_flags == 0);
    CHECK(s.vf_ready[1][0] == 0);
    CHECK(s.vf[0][3] == 0x3f800000);
  }
}

TEST_CASE("Rejected Q macros cannot publish a pending result") {
  const std::array<std::uint32_t, 5> invalid[]{
      {19, 4, 1, 2, 0},    {19, 0, 32, 2, 0},   {19, 0, 1, 32, 0},
      {19, 0, 1, 2, 4},    {0x113, 0, 1, 2, 0}, {20, 1, 0, 2, 0},
      {20, 0, 1, 2, 0},    {22, 1, 0, 0, 0},    {22, 0, 1, 0, 0},
      {22, 0, 0, 1, 0},    {22, 0, 0, 0, 1},    {23, 0, 0, 0, 0},
      {0x607, 0, 0, 0, 0}, {0x608, 0, 0, 0, 0}};
  for (auto test : invalid) {
    Device f;
    auto &s = f.device.vu_state;
    s.q_ready = 1;
    s.q_pending = 0x40400000;
    s.q_flags = 0x20;
    const auto before = s;
    const auto memory = f.data;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, test[0], test[1], test[2],
                                 test[3], test[4]) == 3);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(f.data == memory);
  }
  for (unsigned mode : {0u, 1u, 2u, 3u}) {
    Device f;
    auto &s = f.device.vu_state;
    if (mode == 0)
      f.device.vu_busy = true;
    if (mode == 1)
      f.device.vu_failed = true;
    if (mode == 2)
      s.end_pending = 1;
    if (mode == 3) {
      s.flag_count = 1;
      s.flag_pending[0][3] = 1;
      s.flag_pending[0][4] = 3;
    }
    const auto before = s;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, 22, 0, 0, 0, 0) != 0);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
  }
}

TEST_CASE(
    "Unary macros preserve flags and capture masked overlapping sources") {
  const std::array<std::uint32_t, 4> floating{0x3fc00000, 0xc0100000,
                                              0x3e000000, 0xbf000000};
  const std::array<std::uint32_t, 4> integer{24, 0xffffffdc, 2, 0xfffffff8};
  const std::array<std::uint32_t, 4> raw{0xff800001, 0x80000001, 0xdeadbeef,
                                         0x80000000};
  struct Literal {
    unsigned kind, scale;
    std::array<std::uint32_t, 4> expected;
  };
  const Literal cases[]{
      {23, 0, {0x7f800001, 1, 0x5eadbeef, 0}},
      {24, 0, {1, 0xfffffffe, 0, 0}},
      {24, 4, {24, 0xffffffdc, 2, 0xfffffff8}},
      {24, 12, {6144, 0xffffdc00, 512, 0xfffff800}},
      {24, 15, {49152, 0xfffee000, 4096, 0xffffc000}},
      {25, 0, {0x41c00000, 0xc2100000, 0x40000000, 0xc1000000}},
      {25, 4, {0x3fc00000, 0xc0100000, 0x3e000000, 0xbf000000}},
      {25, 12, {0x3bc00000, 0xbc100000, 0x3a000000, 0xbb000000}},
      {25, 15, {0x3a400000, 0xba900000, 0x38800000, 0xb9800000}},
      {26, 0, raw},
      {27, 0, {0x80000001, 0xdeadbeef, 0x80000000, 0xff800001}}};
  for (const auto &test : cases)
    for (unsigned mask = 0; mask < 16; ++mask)
      for (unsigned dest : {0u, 1u, 2u}) {
        Device f;
        auto &s = f.device.vu_state;
        s.micro_pc = 4096;
        s.end_pending = 2;
        s.mac = 0x1234;
        s.status = 0xabc;
        auto source = test.kind == 24   ? floating
                      : test.kind == 25 ? integer
                                        : raw;
        std::copy(source.begin(), source.end(), s.vf[1]);
        std::fill_n(s.vf[2], 4, 0xdeadbeef);
        s.acc[3] = 0xabcdef01;
        auto expected = s;
        if (dest)
          for (unsigned c = 0; c < 4; ++c)
            if (mask & (8u >> c))
              expected.vf[dest][c] = test.expected[c];
        const auto memory = f.data;
        REQUIRE(reemotion_vu0_macro_v1(&f.device.view, test.kind, dest, 1,
                                       test.scale, mask) == 0);
        CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
        CHECK(f.data == memory);
      }
}

TEST_CASE(
    "Macro conversion saturates safely and VNOP preserves visible state") {
  for (unsigned scale : {0u, 4u, 12u, 15u}) {
    Device f;
    auto &s = f.device.vu_state;
    const std::array<std::uint32_t, 4> source{0x7f800001, 0xff800001, 1,
                                              0x80000001};
    std::copy(source.begin(), source.end(), s.vf[1]);
    s.status = 0xabc;
    s.mac = 0x1234;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 24, 2, 1, scale, 15) == 0);
    CHECK(s.vf[2][0] == 0x7fffffff);
    CHECK(s.vf[2][1] == 0x80000000);
    CHECK(s.vf[2][2] == 0);
    CHECK(s.vf[2][3] == 0);
    CHECK(s.mac == 0x1234);
    CHECK(s.status == 0xabc);
    const auto before = s;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 30, 0, 0, 0, 0) == 0);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
  }
}

TEST_CASE("Outer macros preserve w ACC and capture aliased xyz inputs") {
  for (unsigned dest : {0u, 1u, 2u, 3u}) {
    Device f;
    auto &s = f.device.vu_state;
    const std::array<std::uint32_t, 4> a{0x3f800000, 0x40000000, 0x40400000,
                                         0x40800000};
    const std::array<std::uint32_t, 4> b{0x40000000, 0x40800000, 0x41000000,
                                         0x41800000};
    std::copy(a.begin(), a.end(), s.vf[1]);
    std::copy(b.begin(), b.end(), s.vf[2]);
    s.acc[3] = 0x42800000;
    s.vf[3][3] = 0xabcdef01;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 28, 0, 1, 2, 14) == 0);
    const std::array<std::uint32_t, 4> acc{0x41800000, 0x40c00000, 0x40800000,
                                           0x42800000};
    CHECK(std::equal(acc.begin(), acc.end(), s.acc));
    const auto w = s.vf[dest][3];
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 29, dest, 2, 1, 14) == 0);
    const std::array<std::uint32_t, 3> result{0x40800000, 0xc0000000, 0};
    if (dest)
      CHECK(std::equal(result.begin(), result.end(), s.vf[dest]));
    CHECK(s.vf[dest][3] == w);
    CHECK(std::equal(acc.begin(), acc.end(), s.acc));
    CHECK(s.mac == 0x42);
    CHECK(s.status == 0xc3);
  }
}

TEST_CASE("Unary outer and NOP parameters reject before effects") {
  const std::array<std::uint32_t, 5> invalid[]{
      {23, 1, 2, 1, 15},    {0x117, 1, 2, 0, 15}, {24, 1, 2, 1, 15},
      {25, 1, 2, 16, 15},   {26, 1, 2, 1, 15},    {0x11b, 1, 2, 0, 15},
      {28, 1, 2, 3, 14},    {28, 0, 2, 3, 15},    {29, 1, 2, 3, 0},
      {0x11d, 1, 2, 3, 14}, {30, 1, 0, 0, 0},     {30, 0, 1, 0, 0},
      {30, 0, 0, 1, 0},     {30, 0, 0, 0, 1},     {0x11e, 0, 0, 0, 0},
      {43, 0, 0, 0, 0}};
  for (auto test : invalid) {
    Device f;
    auto &s = f.device.vu_state;
    s.vf_ready[2][0] = 3;
    const auto before = s;
    const auto memory = f.data;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, test[0], test[1], test[2],
                                 test[3], test[4]) == 3);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(f.data == memory);
  }
}

TEST_CASE(
    "Integer immediate and raw VI transfers preserve flags and constants") {
  for (unsigned raw = 0; raw < 32; ++raw)
    for (unsigned dest : {0u, 1u, 2u}) {
      Device f;
      auto &s = f.device.vu_state;
      s.vi[1] = 0xfff8;
      s.vi[2] = 0x1234;
      s.mac = 0x52;
      s.status = 0xc3;
      s.micro_pc = 4096;
      s.end_pending = 2;
      auto expected = s;
      if (dest)
        expected.vi[dest] = static_cast<std::uint16_t>(
            0xfff8 + static_cast<int>(raw) - ((raw & 16) ? 32 : 0));
      REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 31, dest, 1, raw, 0) == 0);
      CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
    }
  for (unsigned mask = 0; mask < 16; ++mask)
    for (unsigned dest : {0u, 1u, 31u})
      for (unsigned source : {0u, 15u}) {
        Device f;
        auto &s = f.device.vu_state;
        s.vi[15] = 0x8001;
        s.mac = 0x52;
        s.status = 0xc3;
        auto expected = s;
        if (dest)
          for (unsigned c = 0; c < 4; ++c)
            if (mask & (8u >> c))
              expected.vf[dest][c] = source ? 0xffff8001 : 0;
        REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 32, dest, source, 0,
                                       mask) == 0);
        CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
      }
  constexpr std::uint32_t raw[]{0xff803456, 0x0000dcba, 0x7fc08001, 0xdead1234};
  for (unsigned c = 0; c < 4; ++c)
    for (unsigned dest : {0u, 15u})
      for (unsigned source : {0u, 31u}) {
        Device f;
        auto &s = f.device.vu_state;
        std::copy_n(raw, 4, s.vf[31]);
        s.vi[15] = 0x55aa;
        s.mac = 0x52;
        s.status = 0xc3;
        auto expected = s;
        if (dest)
          expected.vi[dest] = source ? raw[c] & 0xffff : 0;
        REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 33, dest, source, 0,
                                       c) == 0);
        CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
      }
}

TEST_CASE(
    "Updating and integer load macros capture addresses before writeback") {
  for (unsigned kind : {34u, 35u, 36u, 37u})
    for (unsigned mask = 0; mask < 16; ++mask)
      for (unsigned base : {0u, 1u, 255u, 256u, 1023u, 1024u, 65535u})
        for (unsigned source : {0u, 1u})
          for (unsigned dest : {0u, 1u, 2u}) {
            CAPTURE(kind);
            CAPTURE(mask);
            CAPTURE(base);
            CAPTURE(source);
            CAPTURE(dest);
            Device f;
            auto &s = f.device.vu_state;
            s.vi[1] = base;
            s.vi[2] = 0xabcd;
            s.micro_pc = 16;
            s.end_pending = 2;
            s.mac = 0x52;
            s.status = 0xc3;
            for (unsigned c = 0; c < 4; ++c) {
              s.vf[1][c] = 0xaabb8000 + c;
              s.vf[2][c] = 0xffcc9000 + c;
            }
            for (unsigned word = 0; word < 1024; ++word) {
              const std::uint32_t value = 0xa5000000 + word;
              std::memcpy(f.data.data() + word * 4, &value, 4);
            }
            auto before = s, expected = s;
            const auto memory = f.data;
            auto wanted = f.data;
            unsigned address = source ? base : 0;
            const bool decrement = kind == 35 || kind == 36;
            const auto updated =
                source ? ((address + (decrement ? 0xffff : 1)) & 0xffff) : 0;
            if (decrement)
              address = updated;
            if ((kind == 37 && (!mask || (mask & (mask - 1)))) ||
                (mask && (address & 0x400))) {
              s.vf_ready[31][3] = 3;
              before = s;
              CHECK(reemotion_vu0_macro_v1(&f.device.view, kind, dest, source,
                                           0, mask) == 3);
              CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
              CHECK(f.data == memory);
              continue;
            }
            const auto offset = (address & 255) * 16;
            for (unsigned c = 0; c < 4; ++c)
              if (mask & (8u >> c)) {
                if (kind == 36) {
                  const std::uint32_t value =
                      dest ? s.vf[dest][c] : (c == 3 ? 0x3f800000 : 0);
                  std::memcpy(wanted.data() + offset + c * 4, &value, 4);
                } else {
                  const std::uint32_t value =
                      0xa5000000 + (address & 255) * 4 + c;
                  if (dest) {
                    if (kind == 37)
                      expected.vi[dest] = value & 0xffff;
                    else
                      expected.vf[dest][c] = value;
                  }
                }
              }
            if (kind != 37 && source)
              expected.vi[source] = updated;
            REQUIRE(reemotion_vu0_macro_v1(&f.device.view, kind, dest, source,
                                           0, mask) == 0);
            CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
            CHECK(f.data == wanted);
          }
}

TEST_CASE("Random macros advance independently of discarded VF writes") {
  Device f;
  auto &s = f.device.vu_state;
  s.mac = 0x52;
  s.status = 0xc3;
  const std::array<std::uint32_t, 4> raw{0x3f923456, 0xfffedcba, 0x80008001,
                                         0xdead1234};
  std::copy(raw.begin(), raw.end(), s.vf[1]);
  for (unsigned c = 0; c < 4; ++c) {
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 40, 0, 1, 0, c) == 0);
    CHECK(s.scalar_r == (raw[c] & 0x7fffff));
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 41, 0, 1, 0, c) == 0);
    CHECK(s.scalar_r == 0);
  }
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 40, 0, 1, 0, 0) == 0);
  for (unsigned mask = 0; mask < 16; ++mask) {
    auto expected = s;
    const auto next = ((s.scalar_r << 1) ^ ((s.scalar_r >> 4) & 1) ^
                       ((s.scalar_r >> 22) & 1)) &
                      0x7fffff;
    expected.scalar_r = next;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 39, 0, 0, 0, mask) == 0);
    CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
    expected = s;
    for (unsigned c = 0; c < 4; ++c)
      if (mask & (8u >> c))
        expected.vf[2][c] = 0x3f800000 | next;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 38, 2, 0, 0, mask) == 0);
    CHECK(std::memcmp(&s, &expected, sizeof(s)) == 0);
  }
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 40, 0, 0, 0, 3) == 0);
  CHECK(s.scalar_r == 0);
  CHECK(s.mac == 0x52);
  CHECK(s.status == 0xc3);
}

TEST_CASE(
    "Clipping macros publish history without modifying arithmetic flags") {
  Device f;
  auto &s = f.device.vu_state;
  s.micro_pc = 4096;
  s.end_pending = 2;
  s.mac = 0x52;
  s.status = 0xc3;
  s.vf[1][0] = 0x40c00000;
  s.vf[1][1] = 0xc0000000;
  s.vf[2][3] = 0x40800000;
  s.vf_ready[2][3] = 3;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 42, 0, 1, 2, 14) == 0);
  CHECK(s.clip == 1);
  CHECK(s.clip_working == 1);
  CHECK(s.flag_count == 0);
  s.vf[1][0] = 0;
  s.vf[1][1] = 0xc0c00000;
  s.vf[1][2] = 0x41000000;
  s.vf[2][3] = 0xc0800000;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 42, 0, 1, 2, 14) == 0);
  CHECK(s.clip == 0x58);
  CHECK(s.clip_working == 0x58);
  CHECK(s.mac == 0x52);
  CHECK(s.status == 0xc3);
  CHECK(s.micro_pc == 4096);
  CHECK(s.end_pending == 2);
}

TEST_CASE("Misc macro parameters reject before dependency or memory effects") {
  const std::array<std::uint32_t, 5> invalid[]{
      {31, 16, 0, 0, 0}, {31, 1, 16, 0, 0},  {31, 1, 1, 32, 0},
      {31, 1, 1, 0, 1},  {32, 1, 16, 0, 15}, {32, 1, 1, 1, 15},
      {33, 16, 1, 0, 0}, {33, 1, 1, 0, 4},   {34, 1, 16, 0, 15},
      {35, 1, 1, 1, 15}, {36, 1, 16, 0, 15}, {37, 16, 1, 0, 15},
      {38, 1, 1, 0, 15}, {39, 1, 0, 1, 15},  {40, 1, 1, 0, 0},
      {41, 0, 1, 0, 4},  {42, 1, 1, 2, 14},  {42, 0, 1, 2, 15},
      {43, 0, 0, 0, 0}};
  for (auto a : invalid) {
    Device f;
    auto &s = f.device.vu_state;
    s.vf_ready[31][3] = 3;
    const auto before = s;
    const auto memory = f.data;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, a[0], a[1], a[2], a[3],
                                 a[4]) == 3);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
    CHECK(f.data == memory);
  }
  for (unsigned kind = 31; kind <= 42; ++kind) {
    Device f;
    auto &s = f.device.vu_state;
    const auto before = s;
    CHECK(reemotion_vu0_macro_v1(&f.device.view, kind | 0x100, 0, 0, 0, 0) ==
          3);
    CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
  }
}

TEST_CASE("Additional vector macros preserve masks, raw selection and flags") {
  const std::array<std::uint32_t, 4> lhs{0x40c00000, 0xc0000000, 0, 0x3f800000};
  const std::array<std::uint32_t, 4> rhs{0x3f800000, 0x40800000, 0, 0xbf800000};
  struct VectorCase {
    unsigned kind;
    std::array<std::uint32_t, 4> expected;
    unsigned mac, status;
  };
  for (const auto &test :
       {VectorCase{5, {0x40e00000, 0x40000000, 0, 0}, 3, 0x41},
        VectorCase{6, {0x40c00000, 0xc1000000, 0, 0xbf800000}, 0x52, 0xc3},
        VectorCase{7, {0x40c00000, 0x40800000, 0, 0x3f800000}, 0x1234, 0xabc},
        VectorCase{
            8, {0x3f800000, 0xc0000000, 0, 0xbf800000}, 0x1234, 0xabc}}) {
    for (unsigned mask : {0u, 9u, 15u}) {
      Device f;
      auto &s = f.device.vu_state;
      std::copy(lhs.begin(), lhs.end(), s.vf[1]);
      std::copy(rhs.begin(), rhs.end(), s.vf[2]);
      if (test.kind >= 7) {
        s.mac = 0x1234;
        s.status = 0xabc;
      }
      const auto memory = f.data;
      REQUIRE(reemotion_vu0_macro_v1(&f.device.view, test.kind, 1, 1, 2,
                                     mask) == 0);
      for (unsigned lane = 0; lane < 4; ++lane)
        CHECK(s.vf[1][lane] ==
              ((mask & (8u >> lane)) ? test.expected[lane] : lhs[lane]));
      if (mask == 15 || test.kind >= 7) {
        CHECK(s.mac == test.mac);
        CHECK(s.status == test.status);
      }
      CHECK(s.flag_count == 0);
      CHECK(s.micro_pc == 0);
      CHECK(f.data == memory);
      const auto constant = std::array<std::uint32_t, 4>{0, 0, 0, 0x3f800000};
      REQUIRE(reemotion_vu0_macro_v1(&f.device.view, test.kind, 0, 1, 2, 15) ==
              0);
      CHECK(std::equal(constant.begin(), constant.end(), s.vf[0]));
    }
  }
  for (unsigned kind : {7u, 8u}) {
    Device f;
    auto &s = f.device.vu_state;
    const std::array<std::uint32_t, 4> a{0x7f800000, 0xff800000, 0x80000000, 1};
    const std::array<std::uint32_t, 4> b{0x7f7fffff, 0xff7fffff, 0, 0};
    const auto expect =
        kind == 7 ? std::array<std::uint32_t, 4>{0x7f800000, 0xff7fffff, 0, 1}
                  : std::array<std::uint32_t, 4>{0x7f7fffff, 0xff800000,
                                                 0x80000000, 0};
    std::copy(a.begin(), a.end(), s.vf[1]);
    std::copy(b.begin(), b.end(), s.vf[2]);
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, kind, 2, 1, 2, 15) == 0);
    CHECK(std::equal(expect.begin(), expect.end(), s.vf[2]));
    CHECK(s.mac == 0);
    CHECK(s.status == 0);
  }
}
TEST_CASE("Integer macros wrap, capture overlapping sources and reject bad "
          "operands") {
  for (const auto [kind, a, b, expected] :
       {std::array<unsigned, 4>{9, 0, 1, 0xffff},
        std::array<unsigned, 4>{10, 0xaa55, 0x0ffa, 0x0a50},
        std::array<unsigned, 4>{11, 0xaa55, 0x0ffa, 0xafff}}) {
    Device f;
    auto &s = f.device.vu_state;
    s.vi[1] = a;
    s.vi[2] = b;
    s.mac = 0x5678;
    s.status = 0xabc;
    const auto memory = f.data;
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, kind, 1, 1, 2, 0) == 0);
    CHECK(s.vi[1] == expected);
    CHECK(s.mac == 0x5678);
    CHECK(s.status == 0xabc);
    CHECK(f.data == memory);
    REQUIRE(reemotion_vu0_macro_v1(&f.device.view, kind, 0, 1, 2, 0) == 0);
    CHECK(s.vi[0] == 0);
    for (unsigned invalid : {0u, 1u, 2u, 3u}) {
      const auto before = s;
      CHECK(reemotion_vu0_macro_v1(&f.device.view, kind, invalid == 0 ? 16 : 1,
                                   invalid == 1 ? 16 : 1, invalid == 2 ? 16 : 2,
                                   invalid == 3 ? 1 : 0) == 3);
      CHECK(std::memcmp(&s, &before, sizeof(s)) == 0);
      CHECK(f.data == memory);
    }
  }
}
#if defined(__x86_64__)
TEST_CASE("VU macro arithmetic scopes nearest rounding and restores caller FP "
          "state") {
  struct Restore {
    unsigned saved = _mm_getcsr();
    ~Restore() { _mm_setcsr(saved); }
  } restore;
  _mm_setcsr((restore.saved & ~0x6000u) | 0x4000u);
  const auto caller = _mm_getcsr();
  Device f;
  f.device.vu_state.vf[1][0] = 0x3f800000;
  f.device.vu_state.vf[2][0] = 0xb3800000;
  REQUIRE(reemotion_vu0_macro_v1(&f.device.view, 1, 3, 1, 2, 8) == 0);
  CHECK(f.device.vu_state.vf[3][0] == 0x3f800000);
  CHECK(_mm_getcsr() == caller);
  CHECK(reemotion_vu0_macro_v1(&f.device.view, 99, 3, 1, 2, 8) == 3);
  CHECK(_mm_getcsr() == caller);
}
#endif
TEST_CASE("Synchronous VF providers preserve raw lanes constants and reject "
          "before effects") {
  Device f;
  auto &d = f.device;
  auto &s = d.vu_state;
  s.scalar_r = 0x123456;
  s.status = 0xabc;
  s.vf[0][0] = 0xdeadbeef;
  unsigned __int128 out = 99;
  for (unsigned lock : {0u, 1u}) {
    REQUIRE(reemotion_vu0_vector_write_v1(&d.view, 31, lock,
                                          UINT64_C(0xff80000100000001),
                                          UINT64_C(0x7fc1234580000000)) == 0);
    const auto before = s;
    REQUIRE(reemotion_vu0_vector_read_v1(&d.view, 31, lock, &out) == 0);
    CHECK(static_cast<std::uint64_t>(out) == UINT64_C(0xff80000100000001));
    CHECK(static_cast<std::uint64_t>(out >> 64) ==
          UINT64_C(0x7fc1234580000000));
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
    REQUIRE(reemotion_vu0_vector_read_v1(&d.view, 0, lock, &out) == 0);
    CHECK(out == (static_cast<unsigned __int128>(0x3f800000) << 96));
    REQUIRE(reemotion_vu0_vector_write_v1(&d.view, 0, lock, 1, 2) == 0);
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  }
  const auto before = s;
  for (auto [reg, lock] : {std::pair{32u, 0u}, {31u, 2u}}) {
    out = 99;
    CHECK(reemotion_vu0_vector_read_v1(&d.view, reg, lock, &out) == 3);
    CHECK(out == 99);
    CHECK(reemotion_vu0_vector_write_v1(&d.view, reg, lock, 3, 4) == 3);
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  }
  for (bool failed : {false, true}) {
    d.vu_failed = failed;
    d.vu_busy = !failed;
    out = 99;
    CHECK(reemotion_vu0_vector_read_v1(&d.view, 31, 0, &out) == 4);
    CHECK(out == 99);
    CHECK(reemotion_vu0_vector_write_v1(&d.view, 31, 1, 5, 6) == 4);
    CHECK(std::memcmp(&s, &before, sizeof s) == 0);
  }
  CHECK(reemotion_vu0_vector_read_v1(nullptr, 0, 0, &out) == 3);
  CHECK(reemotion_vu0_vector_read_v1(&d.view, 0, 0, nullptr) == 3);
  CHECK(reemotion_vu0_vector_write_v1(nullptr, 0, 0, 0, 0) == 3);
}
TEST_CASE("VU0 mapping accepts exact banks and declared aliases only") {
  for (auto base : {0x11000000U, 0x91000000U, 0xb1000000U, 0x11004000U,
                    0x91004000U, 0xb1004000U}) {
    const auto bank =
        (base & 0x4000) ? REEMOTION_STUB_VU_DATA : REEMOTION_STUB_VU_MICRO;
    for (auto width : {1U, 2U, 4U, 8U, 16U}) {
      std::uint32_t offset = 99;
      CHECK(reemotion_fixed_address_v0(base + 4096 - width, width, &offset) ==
            bank);
      CHECK(offset == 4096 - width);
      CHECK(reemotion_fixed_address_v0(base + 4096 - width + 1, width,
                                       &offset) == 0);
      CHECK(reemotion_fixed_address_v0(UINT64_C(0xffffffff00000000) | base,
                                       width, &offset) ==
            (base & 0x80000000 ? bank : 0));
    }
  }
  for (auto a : {0x11001000U, 0x11002000U, 0x11005000U, 0x11010000U,
                 0x51000000U, 0xd1000000U}) {
    std::uint32_t offset;
    CHECK(reemotion_fixed_address_v0(a, 1, &offset) == 0);
  }
}
TEST_CASE(
    "VU0 CCR widths sticky flags readonly registers and CMSAR0 are explicit") {
  Device f;
  auto &d = f.device;
  auto &s = d.vu_state;
  for (unsigned lock : {0u, 1u}) {
    std::uint32_t out = 99;
    for (unsigned reg = 0; reg < 16; ++reg) {
      REQUIRE(reemotion_vu0_control_write_v1(&d.view, reg, lock, 0x12348001) ==
              0);
      REQUIRE(reemotion_vu0_control_read_v1(&d.view, reg, lock, &out) == 0);
      CHECK(out == (reg ? 0x8001 : 0));
      CHECK(s.vi_ready[reg] == 0);
      CHECK(s.vi_branch_ready[reg] == 0);
    }
    s.status = 0x15;
    REQUIRE(reemotion_vu0_control_write_v1(&d.view, 16, lock, 0xffffffff) == 0);
    CHECK(s.status == 0xfd5);
    REQUIRE(reemotion_vu0_control_write_v1(&d.view, 16, lock, 0) == 0);
    CHECK(s.status == 0x15);
    for (auto [reg, value, expected] :
         {std::array{18u, 0xff123456u, 0x123456u},
          std::array{20u, 0xffaa1234u, 0x2a1234u},
          std::array{21u, 0xff800001u, 0xff800001u},
          std::array{22u, 0x7fc12345u, 0x7fc12345u},
          std::array{27u, 0x1234ffffu, 0xffffu}}) {
      REQUIRE(reemotion_vu0_control_write_v1(&d.view, reg, lock, value) == 0);
      REQUIRE(reemotion_vu0_control_read_v1(&d.view, reg, lock, &out) == 0);
      CHECK(out == expected);
    }
    s.mac = 0x9abc;
    s.micro_pc = 4088;
    const auto before = s;
    for (unsigned reg : {17u, 26u, 29u})
      CHECK(reemotion_vu0_control_write_v1(&d.view, reg, lock, 0xffffffff) ==
            0);
    CHECK(std::memcmp(&before, &s, sizeof s) == 0);
    REQUIRE(reemotion_vu0_control_read_v1(&d.view, 26, lock, &out) == 0);
    CHECK(out == 511);
    REQUIRE(reemotion_vu0_control_read_v1(&d.view, 28, lock, &out) == 0);
    CHECK(out == 0);
    for (unsigned reg : {19u, 23u, 24u, 25u, 30u, 31u, 32u}) {
      out = 99;
      CHECK(reemotion_vu0_control_read_v1(&d.view, reg, lock, &out) == 3);
      CHECK(out == 99);
      CHECK(reemotion_vu0_control_write_v1(&d.view, reg, lock, 1) == 3);
      CHECK(std::memcmp(&before, &s, sizeof s) == 0);
    }
    const auto entry = d.vu_cmsar0;
    REQUIRE(reemotion_vu0_control_write_v1(&d.view, 28, lock, 2) == 0);
    CHECK(d.vu_cmsar0 == entry);
  }
  std::uint32_t out = 99;
  d.vu_busy = true;
  const auto before = s;
  CHECK(reemotion_vu0_control_read_v1(&d.view, 21, 0, &out) == 4);
  CHECK(out == 99);
  CHECK(reemotion_vu0_control_write_v1(&d.view, 21, 0, 0) == 4);
  CHECK(std::memcmp(&before, &s, sizeof s) == 0);
  REQUIRE(reemotion_vu0_control_read_v1(&d.view, 29, 0, &out) == 0);
  CHECK(out == 1);
}
TEST_CASE("VU0 reset preserves memories vector integer and ACC contents and "
          "clears control") {
  Device f;
  auto &d = f.device;
  auto &s = d.vu_state;
  f.micro.fill(42);
  f.data.fill(71);
  s.vf[3][2] = 0x40000000;
  s.vi[2] = 123;
  s.acc[1] = 0x40800000;
  s.vf[0][0] = 77;
  s.vi[0] = 13;
  s.status = s.mac = 99;
  s.end_pending = 2;
  s.branch_pending = 1;
  s.branch_target = 16;
  s.branch_pc = 8;
  s.vi_ready[2] = 2;
  s.vi_branch_ready[2] = 1;
  s.vi_history[0][2] = 122;
  s.vi_history_count = s.vi_history_cursor = 1;
  s.history_reserved[0] = 7;
  s.scalar_i = 0x7f800001;
  s.scalar_q = 0xff800001;
  s.scalar_r = 0x123456;
  s.random_reserved[0] = 1;
  s.q_pending = 0x40000000;
  s.q_ready = 6;
  s.q_flags = 0x20;
  s.clip = 0x123;
  s.clip_working = 0x456;
  s.flag_count = 1;
  s.flag_pending[0][2] = 0x456;
  s.flag_pending[0][3] = 4;
  s.flag_pending[0][4] = 3;
  s.scalar_reserved[0] = 1;
  s.vf_ready[3][2] = 3;
  auto before = s;
  CHECK(reemotion_vu0_control_write_v1(&d.view, 28, 0, 4) == 3);
  CHECK(reemotion_vu0_control_write_v1(&d.view, 19, 0, 2) == 3);
  CHECK(reemotion_vu0_control_write_v1(&d.view, 28, 2, 2) == 3);
  CHECK(std::memcmp(&before, &s, sizeof(s)) == 0);
  CHECK(reemotion_vu0_control_write_v1(&d.view, 28, 1, 0) == 0);
  CHECK(std::memcmp(&before, &s, sizeof(s)) == 0);
  REQUIRE(reemotion_vu0_control_write_v1(&d.view, 28, 1, 2) == 0);
  CHECK(s.vf[3][2] == 0x40000000);
  CHECK(s.vi[2] == 123);
  CHECK(s.acc[1] == 0x40800000);
  CHECK(s.vf[0][0] == 0);
  CHECK(s.vf[0][3] == 0x3f800000);
  CHECK(s.vi[0] == 0);
  CHECK(s.mac == 0);
  CHECK(s.status == 0);
  CHECK(s.branch_pending == 0);
  CHECK(s.end_pending == 0);
  CHECK(s.vf_ready[3][2] == 0);
  CHECK(s.vi_ready[2] == 0);
  CHECK(s.vi_branch_ready[2] == 0);
  CHECK(s.vi_history[0][2] == 0);
  CHECK(s.vi_history_count == 0);
  CHECK(s.vi_history_cursor == 0);
  CHECK(s.history_reserved[0] == 0);
  CHECK(s.scalar_i == 0x7f800001);
  CHECK(s.scalar_q == 0xff800001);
  CHECK(s.scalar_r == 0x123456);
  CHECK(s.random_reserved[0] == 0);
  CHECK(s.q_pending == 0);
  CHECK(s.q_ready == 0);
  CHECK(s.q_flags == 0);
  CHECK(s.clip == 0);
  CHECK(s.clip_working == 0);
  CHECK(s.flag_count == 0);
  CHECK(s.flag_reserved == 0);
  for (auto &row : s.flag_pending)
    for (auto value : row)
      CHECK(value == 0);
  CHECK(s.scalar_reserved[0] == 0);
  CHECK(f.micro[0] == 42);
  CHECK(f.data[0] == 71);
  std::uint32_t out = 0x1234;
  CHECK(reemotion_vu0_control_read_v1(&d.view, 28, 0, &out) == 0);
  CHECK(out == 0);
  out = 0x1234;
  CHECK(reemotion_vu0_control_read_v1(&d.view, 29, 2, &out) == 3);
  CHECK(out == 0x1234);
  REQUIRE(reemotion_vu0_control_read_v1(&d.view, 29, 1, &out) == 0);
  CHECK(out == 0);
}
TEST_CASE("Synchronous VU0 start preserves unsupported entry and never replays "
          "committed effects") {
  Device f;
  auto &d = f.device;
  ReEmotionVuReplyV1 reply{};
  auto before = d.vu_state;
  CHECK(reemotion_vu0_start_v1(&d.view, 1, &reply) == 3);
  CHECK(std::memcmp(&before, &d.vu_state, sizeof(before)) == 0);
  f.pair(0, 0xffffffff); // unsupported first pair
  CHECK(reemotion_vu0_start_v1(&d.view, 0, &reply) == 3);
  CHECK(reply.retired == 0);
  CHECK(std::memcmp(&before, &d.vu_state, sizeof(before)) == 0);
  f.pair(0, 0x8000033c, 0x400002ff);
  f.pair(8, 0x8000033c); // E,NOP slot
  for (unsigned n = 0; n < 2; ++n) {
    REQUIRE(reemotion_vu0_start_v1(&d.view, 0, &reply) == 0);
    CHECK(reply.retired == 2);
    CHECK(reply.stop_pc == 16);
    CHECK(d.vu_state.end_pending == 2);
  }
  CHECK(d.vu_starts == 2);
  CHECK(d.vu_retired == 4);
  d.vu_state.vf[1][0] = 77;
  f.pair(0, 0x03e00800);
  f.pair(8, 0xffffffff); // SQ commits data, then unsupported pair
  REQUIRE(reemotion_vu0_start_v1(&d.view, 0, &reply) == 4);
  CHECK(reply.retired == 1);
  CHECK(d.vu_failed);
  CHECK(f.data[0] == 77);
  auto stopped = d.vu_state;
  auto retired = d.vu_retired;
  f.data[0] = 88;
  CHECK(reemotion_vu0_start_v1(&d.view, 0, &reply) == 4);
  CHECK(std::memcmp(&stopped, &d.vu_state, sizeof(stopped)) == 0);
  CHECK(d.vu_retired == retired);
  CHECK(f.data[0] == 88);
  CHECK(reemotion_vu0_control_write_v1(&d.view, 28, 0, 2) == 4);
  Device limited;
  limited.pair(0, 0x8000033c, 0x400002ff);
  limited.pair(8, 0x8000033c);
  limited.device.vu_pair_limit = 1;
  CHECK(reemotion_vu0_start_v1(&limited.device.view, 0, &reply) == 4);
  CHECK(reply.retired == 1);
  CHECK(limited.device.vu_failed);
  CHECK(limited.device.vu_state.end_pending == 1);
  Device invalid;
  invalid.pair(0, 0x8000033c, 0x400002ff);
  invalid.pair(8, 0x8000033c);
  invalid.device.vu_state.reserved[0] = 1;
  CHECK(reemotion_vu0_start_v1(&invalid.device.view, 0, &reply) == 4);
  CHECK(reply.retired == 0);
  CHECK(invalid.device.vu_failed); // Failure is never a retryable Unsupported.
}
#ifdef REEMOTION_TEST_NATIVE_SERIAL
TEST_CASE("EE VF packages require both explicitly typed vector exports") {
  auto package = bytes("REEMOTION_TEST_VU0_HOST_ELF");
  const runtime::MemoryExports memory{
      reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2};
  const runtime::Vu0Exports exports{
      reemotion_vu0_start_v1,         reemotion_vu0_control_read_v1,
      reemotion_vu0_control_write_v1, reemotion_vu0_vector_read_v1,
      reemotion_vu0_vector_write_v1,  reemotion_vu0_macro_v1};
  for (bool missing_read : {false, true}) {
    auto partial = exports;
    if (missing_read)
      partial.vector_read = nullptr;
    else
      partial.vector_write = nullptr;
    auto loaded = runtime::load_host_package(
        package, memory, reemotion::runtime::default_hle_exports(), partial);
    REQUIRE_FALSE(loaded);
    CHECK(loaded.error().kind == runtime::LoadErrorKind::binding);
    CHECK(loaded.error().message.find(missing_read ? "vector_read"
                                                   : "vector_write") !=
          std::string::npos);
  }
  auto loaded = runtime::load_host_package(
      package, memory, reemotion::runtime::default_hle_exports(), exports);
  REQUIRE(loaded);
}
TEST_CASE("Fresh complete EE VU0 packages use native blocks or force "
          "interpreter and cleanly terminate") {
  for (const char *prefix : {"VU0"}) {
    const auto stem = std::string("REEMOTION_TEST_") + prefix;
    auto package = bytes((stem + "_HOST_ELF").c_str());
    const auto output = expected((stem + "_OUTPUT").c_str());
    for (auto engine : {runtime::SerialEngine::automatic,
                        runtime::SerialEngine::interpreter}) {
      runtime::SerialOptions options;
      options.engine = engine;
      options.cop2 = interpreter::Cop2Access::enabled;
      options.interpreter.instruction_limit = 10000000;
      options.vu_pair_limit = 100000;
      auto result = runtime::execute_serial_package(package, options);
      REQUIRE_MESSAGE(result, (result ? "" : result.error().message));
      CHECK(result->output == output);
      CHECK(result->exit_code == 0);
      CHECK(result->context.gpr[0] == 0);
      CHECK(result->context.gpr[2] == 0);
      CHECK(result->context.service_sequence == 1);
      CHECK(result->context.pending_operation == 0);
      CHECK(result->context.control_flags == 0);
      CHECK(result->transmitted_bytes == output.size());
      CHECK(result->vu_starts == 11);
      CHECK(result->vu_retired > 0);
      if (engine == runtime::SerialEngine::interpreter) {
        CHECK(result->vu_native_blocks == 0);
        CHECK(result->vu_interpreted_blocks > 0);
      } else {
        CHECK(result->vu_native_blocks > 0);
        CHECK_FALSE(result->used_interpreter);
      }
    }
  }
}
TEST_CASE("Full EE VU0 packages require typed exports and layout3 and reject "
          "older minor containers") {
  auto package = bytes("REEMOTION_TEST_VU0_HOST_ELF");
  const runtime::MemoryExports memory{
      reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2};
  auto missing = runtime::load_host_package(
      package, memory, reemotion::runtime::default_hle_exports());
  REQUIRE_FALSE(missing);
  CHECK(missing.error().kind == runtime::LoadErrorKind::binding);
  const runtime::Vu0Exports vu{reemotion_vu0_start_v1,
                               reemotion_vu0_control_read_v1,
                               reemotion_vu0_control_write_v1};
  auto get = [&](std::size_t at, unsigned n) {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i)
      v |= std::uint64_t(std::to_integer<unsigned>(package[at + i])) << (8 * i);
    return v;
  };
  auto put = [&](std::size_t at, std::uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
      package[at + i] = std::byte(v >> (8 * i));
  };
  std::size_t note = 0;
  for (unsigned i = 0; i < 5; ++i) {
    auto at = 64 + 56 * i;
    if (get(at, 4) == 4)
      note = get(at + 8, 8);
  }
  REQUIRE(note);
  auto manifest = get(note + 40, 8);
  for (unsigned revision :
       {2u,  3u,  4u,  5u,  6u,  7u,  8u,  9u,  10u, 11u, 12u, 13u, 14u, 15u,
        16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u}) {
    put(note + 32, (revision << 16) | 3, 4);
    put(manifest + 8, (revision << 16) | 3, 4);
    auto old = runtime::load_host_package(
        package, memory, reemotion::runtime::default_hle_exports(), vu);
    REQUIRE_FALSE(old);
    CHECK(old.error().message.find("3." + std::to_string(revision)) !=
          std::string::npos);
    CHECK(old.error().message.find("3.29") != std::string::npos);
  }
  put(note + 32, reemotion::aot::package_protocol, 4);
  put(manifest + 8, reemotion::aot::package_protocol, 4);
  const auto imports = get(manifest + 72, 8), count = get(manifest + 80, 4);
  std::size_t vu_import = 0;
  for (unsigned i = 0; i < count; ++i)
    if (get(imports + 64 * i + 4, 4) == 10)
      vu_import = imports + 64 * i;
  REQUIRE(vu_import);
  put(vu_import + 12, 1, 4);
  auto bad_import = runtime::load_host_package(
      package, memory, reemotion::runtime::default_hle_exports(), vu);
  REQUIRE_FALSE(bad_import);
  CHECK(bad_import.error().message.find("memory-layout=3") !=
        std::string::npos);
  put(vu_import + 12, 3, 4);
  put(manifest + 28, 1, 4);
  auto wrong = runtime::load_host_package(
      package, memory, reemotion::runtime::default_hle_exports(), vu);
  REQUIRE_FALSE(wrong);
  CHECK(wrong.error().kind == runtime::LoadErrorKind::unsupported);
}
TEST_CASE("Absent VU directory interprets actual uploaded bytes and stale "
          "native candidates do not hide changed results") {
  auto elf = aot::parse_ps2_elf(bytes("REEMOTION_TEST_VU0_ELF"));
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  auto blocks = aot::discover_vu0_blocks(*module);
  REQUIRE(blocks);
  REQUIRE_FALSE(blocks->empty());
  auto make = [&](std::span<const ps2::VuBlock> selected) {
    auto object = reemotion::test::compile_object(
        *module, {aot::LlvmOptimization::o3}, {}, selected);
    REQUIRE(object);
    auto package = aot::link_single_object(*object);
    REQUIRE(package);
    return std::move(*package);
  };
  runtime::SerialOptions options;
  options.engine = runtime::SerialEngine::automatic;
  options.cop2 = interpreter::Cop2Access::enabled;
  options.vu_pair_limit = 100000;
  auto result = runtime::execute_serial_package(make({}), options);
  REQUIRE(result);
  CHECK(result->output == expected("REEMOTION_TEST_VU0_OUTPUT"));
  CHECK(result->exit_code == 0);
  CHECK(result->vu_native_blocks == 0);
  CHECK(result->vu_interpreted_blocks > 0);
  const auto micro = bytes("REEMOTION_TEST_VU0_CONTROL_BYTES");
  auto it = std::search(module->image.bytes.begin(), module->image.bytes.end(),
                        micro.begin(), micro.end());
  REQUIRE(it != module->image.bytes.end());
  // First unconditional branch slot: iaddiu vi03,vi03,1 becomes ...,2.
  REQUIRE(std::to_integer<unsigned>(it[6 * 8]) == 1);
  it[6 * 8] = std::byte{2};
  result = runtime::execute_serial_package(make(*blocks), options);
  REQUIRE(result);
  CHECK(result->exit_code == 4);
  CHECK(result->vu_interpreted_blocks > 0);
  CHECK(result->vu_native_blocks > 0);
  CHECK(result->output.find(
            "b_taken.slot.x actual=0x00000002 expected=0x00000001") !=
        std::string::npos);
  CHECK(result->output.find("VU0 control FAIL") != std::string::npos);
  const auto *destination =
      std::getenv("REEMOTION_TEST_VU0_CONTROL_CHANGED_OUTPUT");
  REQUIRE(destination);
  std::ofstream output(destination, std::ios::binary);
  REQUIRE(output.good());
  output << result->output;
  REQUIRE(output.good());
}
#endif
