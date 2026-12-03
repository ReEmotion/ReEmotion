#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "vu_arithmetic_entry.hpp"
#include "vu_fixture.hpp"
#include <xmmintrin.h>
extern "C" std::uint32_t REEMOTION_TEST_VU_ARITH_ENTRY(const void *, void *,
                                                       ReEmotionVuStateV7 *,
                                                       std::uint64_t,
                                                       ReEmotionVuReplyV1 *);
static std::uint32_t run_native(const void *micro, void *data,
                                ReEmotionVuStateV7 *state) {
  ReEmotionVuReplyV1 reply{};
  return REEMOTION_TEST_VU_ARITH_ENTRY(micro, data, state, 0, &reply);
}
using namespace reemotion::interpreter::vu;

TEST_CASE(
    "Offline O3 VU arithmetic kernel agrees with independent interpreter") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_ARITH_BYTES");
  auto native_data = vu_test::inputs(), interpreted_data = native_data;
  ReEmotionVuStateV7 native{}, interpreted{};
  auto r = vu_test::run(micro, interpreted_data, interpreted);
  REQUIRE(r);
  REQUIRE(r->reason == ExitReason::completed);
  CHECK(run_native(micro.data(), native_data.data(), &native) == 0);
  CHECK(native_data == interpreted_data);
  CHECK(std::memcmp(&native, &interpreted, sizeof native) == 0);
  vu_test::check_results(native_data);
  // The kernel restores caller FP status as well as its control bits.
  auto saved = _mm_getcsr();
  _mm_setcsr(0x1fbf);
  auto caller = _mm_getcsr();
  native = {};
  native_data = vu_test::inputs();
  CHECK(run_native(micro.data(), native_data.data(), &native) == 0);
  CHECK(_mm_getcsr() == caller);
  _mm_setcsr(saved);
  for (auto bits : {0x7f800000u, 0xff800001u, 0x00800000u, 0x80000001u}) {
    native_data = vu_test::inputs();
    vu_test::word(native_data, 0, bits);
    interpreted_data = native_data;
    native = {};
    native.mac = 0x1234;
    native.status = 0x30;
    interpreted = native;
    r = vu_test::run(micro, interpreted_data, interpreted);
    REQUIRE(r);
    REQUIRE(r->reason == ExitReason::completed);
    REQUIRE(run_native(micro.data(), native_data.data(), &native) == 0);
    CHECK(native_data == interpreted_data);
    CHECK(std::memcmp(&native, &interpreted, sizeof native) == 0);
  }
  native = {};
  native_data = vu_test::inputs();
  interpreted_data = native_data;
  for (unsigned r = 0; r < 32; ++r)
    for (unsigned c = 0; c < 4; ++c)
      native.vf[r][c] = 0x12340000 + r * 4 + c;
  for (unsigned r = 0; r < 16; ++r)
    native.vi[r] = 0xab00 + r;
  native.status = 0xabc0;
  native.mac = 0xdef0;
  interpreted = native;
  r = vu_test::run(micro, interpreted_data, interpreted);
  REQUIRE(r);
  REQUIRE(r->reason == ExitReason::completed);
  REQUIRE(run_native(micro.data(), native_data.data(), &native) == 0);
  CHECK(native_data == interpreted_data);
  CHECK(std::memcmp(&native, &interpreted, sizeof native) == 0);
}

TEST_CASE(
    "Offline VU guards reject changed bytes or entry state before effects") {
  auto micro = vu_test::micro("REEMOTION_TEST_VU0_ARITH_BYTES");
  auto data = vu_test::inputs();
  auto before_data = data;
  ReEmotionVuStateV7 state{}, before{};
  vu_test::word(micro, 0x64, 0x01e208ec);
  CHECK(run_native(micro.data(), data.data(), &state) == 1);
  CHECK(data == before_data);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  auto r = vu_test::run(micro, data, state);
  REQUIRE(r);
  CHECK(r->reason == ExitReason::completed);
  CHECK(vu_test::word(data, 256) == 0xc0800000);
  micro = vu_test::micro("REEMOTION_TEST_VU0_ARITH_BYTES");
  for (unsigned kind = 0; kind < 10; ++kind) {
    state = {};
    data = before_data;
    if (kind == 0)
      state.micro_pc = 8;
    if (kind == 1)
      state.end_pending = 1;
    if (kind == 2)
      state.vf_ready[1][0] = 4; // invalid, not merely pending
    if (kind == 3)
      state.reserved[0] = 1;
    if (kind == 4)
      state.vi_history_count = 5;
    if (kind == 5)
      state.vi_history_cursor = 4;
    if (kind == 6)
      state.history_reserved[0] = 1;
    if (kind == 7)
      state.vi_history[0][0] = 1;
    if (kind == 8)
      state.vi_branch_ready[1] = 1; // no saved history
    if (kind == 9)
      state.scalar_reserved[2] = 1;
    before = state;
    CHECK(run_native(micro.data(), data.data(), &state) == 2);
    CHECK(data == before_data);
    CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  }
  state = {};
  before = state;
  data = before_data;
  auto saved = _mm_getcsr();
  _mm_setcsr(0xffc0);
  CHECK(run_native(micro.data(), data.data(), &state) == 2);
  CHECK(data == before_data);
  CHECK(std::memcmp(&state, &before, sizeof state) == 0);
  CHECK(_mm_getcsr() == 0xffc0);
  _mm_setcsr(saved);
}
