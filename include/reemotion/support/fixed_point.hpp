#pragma once

#include <compare>
#include <concepts>
#include <limits>
#include <optional>

namespace reemotion::support {

// Unsigned binary fixed point: value = raw / 2^FractionBits. Explicit
// conversions keep scaled counts distinct from whole units. Arithmetic never
// wraps or saturates: failure is empty, with both operands unchanged.
// Integer division discards raw subunits, rounding toward zero.
template <std::unsigned_integral Rep, unsigned FractionBits>
  requires(!std::same_as<Rep, bool> &&
           FractionBits < std::numeric_limits<Rep>::digits)
class FixedPoint {
public:
  using rep = Rep;
  static constexpr unsigned fractional_bits = FractionBits;
  static constexpr Rep scale = Rep{1} << FractionBits;

  constexpr FixedPoint() noexcept = default;

  [[nodiscard]] static constexpr FixedPoint from_raw(Rep value) noexcept {
    return FixedPoint(value);
  }
  [[nodiscard]] static constexpr std::optional<FixedPoint>
  from_integer(Rep value) noexcept {
    if (value > (std::numeric_limits<Rep>::max() >> FractionBits))
      return std::nullopt;
    return from_raw(static_cast<Rep>(value << FractionBits));
  }

  [[nodiscard]] constexpr Rep raw() const noexcept { return value_; }
  [[nodiscard]] constexpr Rep integer() const noexcept {
    return value_ >> FractionBits;
  }
  [[nodiscard]] constexpr Rep fraction_raw() const noexcept {
    return value_ & (scale - 1);
  }
  [[nodiscard]] constexpr Rep ceil_integer() const noexcept {
    // FractionBits==0 cannot round upward. Otherwise the integer portion
    // leaves room in Rep for the carry from the fraction.
    return integer() + (fraction_raw() != 0);
  }

  [[nodiscard]] constexpr std::optional<FixedPoint>
  checked_add(FixedPoint other) const noexcept {
    if (other.value_ > std::numeric_limits<Rep>::max() - value_)
      return std::nullopt;
    return from_raw(static_cast<Rep>(value_ + other.value_));
  }
  [[nodiscard]] constexpr std::optional<FixedPoint>
  checked_sub(FixedPoint other) const noexcept {
    if (other.value_ > value_)
      return std::nullopt;
    return from_raw(static_cast<Rep>(value_ - other.value_));
  }
  // Scaling is by a whole integer, not another fixed-point value.
  [[nodiscard]] constexpr std::optional<FixedPoint>
  checked_mul(Rep factor) const noexcept {
    if (factor && value_ > std::numeric_limits<Rep>::max() / factor)
      return std::nullopt;
    return from_raw(static_cast<Rep>(value_ * factor));
  }
  [[nodiscard]] constexpr std::optional<FixedPoint>
  checked_div(Rep divisor) const noexcept {
    if (!divisor)
      return std::nullopt;
    return from_raw(static_cast<Rep>(value_ / divisor));
  }

  constexpr auto operator<=>(const FixedPoint &) const noexcept = default;

private:
  explicit constexpr FixedPoint(Rep value) noexcept : value_(value) {}
  Rep value_{};
};

} // namespace reemotion::support
