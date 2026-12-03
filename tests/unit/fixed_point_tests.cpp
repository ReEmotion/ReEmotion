#include "reemotion/runtime/ee_clock.hpp"
#include "reemotion/support/fixed_point.hpp"
#include <cstdint>
#include <doctest/doctest.h>
#include <type_traits>

namespace {
using reemotion::runtime::EeClockTicks;
using reemotion::support::FixedPoint;
using Tick = FixedPoint<std::uint64_t, 3>;

static_assert(std::same_as<Tick, EeClockTicks>);
static_assert(sizeof(Tick) == sizeof(std::uint64_t));
static_assert(alignof(Tick) == alignof(std::uint64_t));
static_assert(std::is_trivially_copyable_v<Tick>);
static_assert(std::is_standard_layout_v<Tick>);
static_assert(!std::is_convertible_v<std::uint64_t, Tick>);
static_assert(!std::is_convertible_v<Tick, std::uint64_t>);
static_assert(!std::is_convertible_v<FixedPoint<std::uint64_t, 4>, Tick>);
static_assert(Tick::scale == 8 && Tick::fractional_bits == 3);
static_assert(Tick::from_raw(9).integer() == 1);
static_assert(Tick::from_raw(9).fraction_raw() == 1);
static_assert(Tick::from_integer(2)->raw() == 16);
static_assert(Tick::from_raw(9).checked_add(Tick::from_raw(7))->raw() == 16);
static_assert(!Tick::from_raw(UINT64_MAX).checked_add(Tick::from_raw(1)));
static_assert(!Tick::from_integer(UINT64_MAX));
} // namespace

TEST_CASE("Fixed point retains fractional ticks across arithmetic and ABI raw "
          "values") {
  CHECK(Tick{}.raw() == 0);
  const auto instruction = Tick::from_raw(9);
  auto accumulated = Tick{};
  for (unsigned i = 0; i < 8; ++i) {
    const auto next = accumulated.checked_add(instruction);
    REQUIRE(next);
    accumulated = *next;
  }
  CHECK(accumulated.raw() == 72);
  CHECK(accumulated.integer() == 9);
  CHECK(accumulated.fraction_raw() == 0);
  CHECK(instruction.ceil_integer() == 2);
  CHECK(Tick::from_raw(16).ceil_integer() == 2);
  REQUIRE(accumulated.checked_sub(instruction));
  CHECK(accumulated.checked_sub(instruction)->raw() == 63);

  const auto precise = Tick::from_raw(UINT64_C(9007199254740993));
  CHECK(precise.raw() == UINT64_C(9007199254740993));
  CHECK(precise.integer() == UINT64_C(1125899906842624));
  CHECK(precise.fraction_raw() == 1); // No floating-point precision loss.
  CHECK(Tick::from_raw(UINT64_C(0x8000000000000000)) >
        Tick::from_raw(UINT64_C(0x7fffffffffffffff)));

  ReEmotionMachineV1 machine{};
  machine.ee_cost_fp8 = accumulated.raw();
  CHECK(EeClockTicks::from_raw(machine.ee_cost_fp8) == accumulated);
  CHECK(sizeof(machine.ee_cost_fp8) == 8);
  CHECK(offsetof(ReEmotionMachineV1, ee_cost_fp8) == 16);
}

TEST_CASE(
    "Fixed point rejects overflowing arithmetic without changing operands") {
  const auto max = Tick::from_raw(UINT64_MAX);
  const auto one = Tick::from_raw(1);
  CHECK_FALSE(max.checked_add(one));
  CHECK_FALSE(Tick{}.checked_sub(one));
  CHECK_FALSE(max.checked_mul(2));
  CHECK_FALSE(one.checked_div(0));
  CHECK_FALSE(Tick::from_integer(UINT64_C(2305843009213693952)));
  CHECK(max.raw() == UINT64_MAX);
  CHECK(one.raw() == 1);
  REQUIRE(Tick::from_integer(UINT64_C(2305843009213693951)));
  CHECK(Tick::from_integer(UINT64_C(2305843009213693951))->raw() ==
        UINT64_C(0xfffffffffffffff8));
  CHECK(max.integer() == UINT64_C(2305843009213693951));
  CHECK(max.ceil_integer() == UINT64_C(2305843009213693952));
  REQUIRE(max.checked_add(Tick{}));
  CHECK(max.checked_add(Tick{})->raw() == UINT64_MAX);
  REQUIRE(max.checked_sub(max));
  CHECK(max.checked_sub(max)->raw() == 0);
  REQUIRE(max.checked_mul(0));
  CHECK(max.checked_mul(0)->raw() == 0);
  REQUIRE(max.checked_mul(1));
  CHECK(max.checked_mul(1)->raw() == UINT64_MAX);
  REQUIRE(Tick::from_raw(UINT64_C(0x7fffffffffffffff)).checked_mul(2));
  CHECK(Tick::from_raw(UINT64_C(0x7fffffffffffffff)).checked_mul(2)->raw() ==
        UINT64_C(0xfffffffffffffffe));
  REQUIRE(Tick::from_raw(11).checked_div(2));
  CHECK(Tick::from_raw(11).checked_div(2)->raw() == 5);
  REQUIRE(max.checked_div(1));
  CHECK(max.checked_div(1)->raw() == UINT64_MAX);
}

TEST_CASE(
    "Fixed point supports narrow storage and zero or maximal fractional bits") {
  using Small = FixedPoint<std::uint8_t, 3>;
  for (unsigned raw = 0; raw < 256; ++raw) {
    const auto value = Small::from_raw(static_cast<std::uint8_t>(raw));
    CHECK(unsigned(value.integer()) == raw / 8);
    CHECK(unsigned(value.fraction_raw()) == raw % 8);
    CHECK(unsigned(value.ceil_integer()) == (raw + 7) / 8);
  }
  CHECK_FALSE(Small::from_integer(32));
  REQUIRE(Small::from_integer(31));
  CHECK(unsigned(Small::from_integer(31)->raw()) == 248);
  CHECK_FALSE(Small::from_raw(128).checked_mul(2));
  CHECK_FALSE(Small::from_raw(255).checked_add(Small::from_raw(1)));
  CHECK_FALSE(Small::from_raw(0).checked_sub(Small::from_raw(1)));

  using Whole = FixedPoint<std::uint64_t, 0>;
  REQUIRE(Whole::from_integer(UINT64_MAX));
  CHECK(Whole::from_integer(UINT64_MAX)->integer() == UINT64_MAX);
  CHECK(Whole::from_raw(UINT64_MAX).fraction_raw() == 0);
  CHECK(Whole::from_raw(UINT64_MAX).ceil_integer() == UINT64_MAX);

  using Half = FixedPoint<std::uint64_t, 1>;
  CHECK(Half::from_raw(UINT64_MAX).ceil_integer() ==
        UINT64_C(0x8000000000000000));

  using Fraction = FixedPoint<std::uint64_t, 63>;
  REQUIRE(Fraction::from_integer(1));
  CHECK(Fraction::from_integer(1)->raw() == UINT64_C(0x8000000000000000));
  CHECK_FALSE(Fraction::from_integer(2));
  CHECK(Fraction::from_raw(UINT64_MAX).integer() == 1);
  CHECK(Fraction::from_raw(UINT64_MAX).ceil_integer() == 2);
}
