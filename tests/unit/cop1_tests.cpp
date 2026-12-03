#include "reemotion/ps2/cop1.hpp"
#include <bit>
#include <cfenv>
#include <cmath>
#include <doctest/doctest.h>

using namespace reemotion::ps2;
namespace {
using O = EeOpcode;
constexpr std::uint32_t C = 1U << 23, I = 1U << 17, D = 1U << 16, U = 1U << 14,
                        V = 1U << 15;
Cop1Result numeric(O op, std::uint32_t a, std::uint32_t b = 0,
                   std::uint32_t acc = 0) {
  auto value = evaluate_cop1(op, a, b, acc);
  REQUIRE(value);
  return *value;
}
} // namespace
TEST_CASE("COP1 normal arithmetic, accumulator and multiply-add use "
          "independent vectors") {
  struct Vector {
    O op;
    std::uint32_t a, b, acc, result;
  };
  const Vector vectors[]{
      {O::ADD_S, 0x3fc00000, 0x40200000, 0, 0x40800000},
      {O::SUB_S, 0x3fc00000, 0x40200000, 0, 0xbf800000},
      {O::MUL_S, 0x3fc00000, 0x40200000, 0, 0x40700000},
      {O::DIV_S, 0x40c00000, 0x40000000, 0, 0x40400000},
      {O::SQRT_S, 0, 0x40800000, 0, 0x40000000},
      {O::RSQRT_S, 0x40c00000, 0x40800000, 0, 0x40400000},
      {O::ADDA_S, 0x3fc00000, 0x40200000, 0, 0x40800000},
      {O::SUBA_S, 0x3fc00000, 0x40200000, 0, 0xbf800000},
      {O::MULA_S, 0x3fc00000, 0x40200000, 0, 0x40700000},
      {O::MADD_S, 0x3fc00000, 0x40200000, 0x3fa00000, 0x40a00000},
      {O::MSUB_S, 0x3fc00000, 0x40200000, 0x3fa00000, 0xc0200000},
      {O::MADDA_S, 0x3fc00000, 0x40200000, 0x3fa00000, 0x40a00000},
      {O::MSUBA_S, 0x3fc00000, 0x40200000, 0x3fa00000, 0xc0200000}};
  for (const auto &v : vectors) {
    CAPTURE(v.op);
    auto out = numeric(v.op, v.a, v.b, v.acc);
    CHECK(out.bits == v.result);
    CHECK(out.cause_value == 0);
    CHECK(out.sticky_set == 0);
  }
  // Selected approximation tolerance for these two ordinary finite vectors.
  const auto quotient =
      std::bit_cast<float>(numeric(O::DIV_S, 0x40e00000, 0x40400000).bits);
  const auto root =
      std::bit_cast<float>(numeric(O::SQRT_S, 0, 0x40000000).bits);
  CHECK(std::fabs(double(quotient) - 2.3333333333333333) < 5e-7);
  CHECK(std::fabs(double(root) - 1.4142135623730951) < 3e-7);
  CHECK_FALSE(evaluate_cop1(O::ADDU, 0, 0));
}
TEST_CASE("COP1 exponent255 inputs saturate while exponent-zero inputs flush "
          "with sign") {
  for (auto bits : {0x7f800000U, 0x7fc00000U, 0x7fffffffU}) {
    CHECK(numeric(O::ADD_S, bits, 0).bits == 0x7f7fffff);
    CHECK(numeric(O::ADD_S, bits | 0x80000000, 0).bits == 0xff7fffff);
    CHECK(numeric(O::MUL_S, bits, 0).bits == 0);
  }
  CHECK(numeric(O::ADD_S, 0x00000001, 0x3f800000).bits == 0x3f800000);
  CHECK(numeric(O::MUL_S, 0x807fffff, 0x3f800000).bits == 0x80000000);
  CHECK(numeric(O::C_EQ_S, 0x00000001, 0x80000000).cause_value == C);
  CHECK(numeric(O::C_EQ_S, 0x7f800000, 0x7fffffff).cause_value == C);
}
TEST_CASE(
    "COP1 overflow underflow and product-step flags are explicit deltas") {
  auto over = numeric(O::ADD_S, 0x7f7fffff, 0x7f7fffff);
  CHECK(over.bits == 0x7f7fffff);
  CHECK(over.cause_mask == (V | U));
  CHECK(over.cause_value == V);
  CHECK(over.sticky_set == 0x10);
  over = numeric(O::MUL_S, 0xff7fffff, 0x40000000);
  CHECK(over.bits == 0xff7fffff);
  CHECK(over.cause_value == V);
  const auto under = numeric(O::MUL_S, 0x80800000, 0x3f000000);
  CHECK(under.bits == 0x80000000);
  CHECK(under.cause_value == U);
  CHECK(under.sticky_set == 8);
  // The product is clamped before addition: final zero, but product overflow is
  // retained.
  over = numeric(O::MADD_S, 0x7f7fffff, 0x40000000, 0xff7fffff);
  CHECK((over.bits & 0x7fffffff) == 0);
  CHECK(over.cause_value == V);
  CHECK(over.sticky_set == 0x10);
  auto divide = numeric(O::DIV_S, 0x7f7fffff, 0x00800000);
  CHECK(divide.bits == 0x7f7fffff);
  CHECK(divide.cause_mask == (I | D));
  CHECK(divide.cause_value == 0);
}
TEST_CASE("COP1 division and roots handle zeros negatives and cause masks "
          "without host NaNs") {
  auto out = numeric(O::DIV_S, 0x3f800000, 0x80000000);
  CHECK(out.bits == 0xff7fffff);
  CHECK(out.cause_value == D);
  CHECK(out.sticky_set == 0x20);
  out = numeric(O::DIV_S, 0x80000000, 0);
  CHECK(out.bits == 0xff7fffff);
  CHECK(out.cause_value == I);
  CHECK(out.sticky_set == 0x40);
  out = numeric(O::DIV_S, 0x00800000, 1);
  CHECK(out.cause_value == D);
  out = numeric(O::SQRT_S, 0, 0xc0800000);
  CHECK(out.bits == 0x40000000);
  CHECK(out.cause_value == I);
  CHECK(out.sticky_set == 0x40);
  out = numeric(O::SQRT_S, 0, 0x80000000);
  CHECK(out.bits == 0x80000000);
  CHECK(out.cause_value == 0);
  out = numeric(O::RSQRT_S, 0x40c00000, 0xc0800000);
  CHECK(out.bits == 0x40400000);
  CHECK(out.cause_value == I);
  out = numeric(O::RSQRT_S, 0xbf800000, 0);
  CHECK(out.bits == 0x7f7fffff);
  CHECK(out.cause_value == D);
  out = numeric(O::RSQRT_S, 0x3f800000, 0x80000000);
  CHECK(out.bits == 0xff7fffff);
  CHECK(out.cause_value == D);
}
TEST_CASE("COP1 raw sign moves and extrema preserve extended encodings") {
  CHECK(numeric(O::MOV_S, 0x7fc01234).bits == 0x7fc01234);
  CHECK(numeric(O::MOV_S, 0x7fc01234).cause_mask == 0);
  CHECK(numeric(O::ABS_S, 0xffc01234).bits == 0x7fc01234);
  CHECK(numeric(O::NEG_S, 0x7fc01234).bits == 0xffc01234);
  CHECK(numeric(O::NEG_S, 0).bits == 0x80000000);
  CHECK(numeric(O::ABS_S, 0xffc01234).cause_mask == (V | U));
  CHECK(numeric(O::MAX_S, 0x7fffffff, 0x7f800000).bits == 0x7fffffff);
  CHECK(numeric(O::MIN_S, 0xffffffff, 0xff800000).bits == 0xffffffff);
  CHECK(numeric(O::MAX_S, 0x80000000, 0).bits == 0);
  CHECK(numeric(O::MIN_S, 0x80000000, 0).bits == 0x80000000);
  CHECK(numeric(O::MAX_S, 1, 0).bits == 1);
}
TEST_CASE("COP1 comparisons change only condition and integer conversion is "
          "bounded") {
  CHECK(numeric(O::C_F_S, 0, 0).cause_value == 0);
  CHECK(numeric(O::C_EQ_S, 0, 0x80000000).cause_value == C);
  CHECK(numeric(O::C_LT_S, 0xbf800000, 0x3f800000).cause_value == C);
  CHECK(numeric(O::C_LE_S, 0x40000000, 0x3f800000).cause_value == 0);
  CHECK(numeric(O::C_LE_S, 0x3f800000, 0x3f800000).cause_mask == C);
  for (auto [bits, expected] :
       std::initializer_list<std::pair<std::uint32_t, std::uint32_t>>{
           {0x3ff33333, 1},
           {0xbff33333, 0xffffffff},
           {0x4effffff, 0x7fffff80},
           {0x4f000000, 0x7fffffff},
           {0xcf000000, 0x80000000},
           {0xff800000, 0x80000000},
           {0x7fc00000, 0x7fffffff},
           {0x807fffff, 0}}) {
    auto out = numeric(O::CVT_W_S, bits);
    CHECK(out.bits == expected);
    CHECK(out.cause_mask == 0);
  }
  CHECK(numeric(O::CVT_S_W, 0xffffffff).bits == 0xbf800000);
  CHECK(numeric(O::CVT_S_W, 0x7fffffff).bits == 0x4effffff);
  CHECK(numeric(O::CVT_S_W, 0x80000000).bits == 0xcf000000);
  CHECK(numeric(O::CVT_S_W, 0x01000001).bits == 0x4b800000);
}
TEST_CASE("COP1 helper isolates rounding exceptions and restores the host FP "
          "environment") {
  std::fenv_t saved;
  REQUIRE(std::fegetenv(&saved) == 0);
  REQUIRE(std::fesetround(FE_UPWARD) == 0);
  REQUIRE(std::feclearexcept(FE_ALL_EXCEPT) == 0);
  REQUIRE(std::feraiseexcept(FE_INVALID) == 0);
  const auto check = [&](O op, std::uint32_t a, std::uint32_t b) {
    numeric(op, a, b);
    CHECK(std::fegetround() == FE_UPWARD);
    CHECK(std::fetestexcept(FE_ALL_EXCEPT) == FE_INVALID);
  };
  check(O::DIV_S, 0x40e00000, 0x40400000);
  check(O::MUL_S, 0x00800000, 0x3f000000);
  check(O::CVT_S_W, 0x7fffffff, 0);
  check(O::CVT_W_S, 0x3ff33333, 0);
  check(O::DIV_S, 0, 0);
  check(O::SQRT_S, 0, 0xbf800000);
  CHECK(std::fesetenv(&saved) == 0);
}
