#include <doctest/doctest.h>

#include "reemotion/support/result.hpp"

#include <memory>
#include <string>
#include <type_traits>

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error ReEmotion unit tests must be built without exceptions
#endif
#if defined(__cpp_rtti) || defined(__GXX_RTTI) || defined(_CPPRTTI)
#error ReEmotion unit tests must be built without RTTI
#endif

using reemotion::Error;
using reemotion::failure;
using reemotion::Result;

namespace {
Result<void, std::string> validate(bool valid) {
  if (!valid)
    return failure(std::string("validation failed"));
  return {};
}

Result<int, std::string> compute(bool valid) {
  auto checked = validate(valid);
  if (!checked)
    return failure(std::move(checked).take_error());
  return 42;
}

struct Lifetime {
  int *live;
  explicit Lifetime(int &count) : live(&count) { ++*live; }
  Lifetime(const Lifetime &other) : live(other.live) { ++*live; }
  Lifetime(Lifetime &&other) noexcept
      : live(std::exchange(other.live, nullptr)) {}
  Lifetime &operator=(const Lifetime &) = delete;
  Lifetime &operator=(Lifetime &&) = delete;
  ~Lifetime() {
    if (live)
      --*live;
  }
};

static_assert(!std::is_copy_constructible_v<Result<std::unique_ptr<int>>>);
static_assert(std::is_move_constructible_v<Result<std::unique_ptr<int>>>);
static_assert(std::is_copy_constructible_v<Result<int>>);
static_assert(
    std::is_same_v<decltype(std::declval<Result<int> &>().value()), int &>);
static_assert(
    std::is_same_v<decltype(std::declval<const Result<int> &>().value()),
                   const int &>);
static_assert(
    std::is_same_v<decltype(std::declval<Result<int> &&>().value()), int &&>);
} // namespace

TEST_CASE("Result success, default Error and explicit error propagation") {
  Result<int> value = 7;
  REQUIRE(value.has_value());
  CHECK(static_cast<bool>(value));
  CHECK(*value == 7);
  *value = 8;
  const auto copy = value;
  CHECK(copy.value() == 8);

  Result<int> error = failure(
      Error{std::make_error_code(std::errc::invalid_argument), "bad argument"});
  REQUIRE_FALSE(error.has_value());
  CHECK_FALSE(static_cast<bool>(error));
  CHECK(error.error().code == std::errc::invalid_argument);
  CHECK(error.error().message == "bad argument");
  const auto &const_error = error;
  CHECK(const_error.error().message == "bad argument");
  const auto extracted = std::move(error).take_error();
  CHECK(extracted.code == std::errc::invalid_argument);
  CHECK(extracted.message == "bad argument");

  auto successful = compute(true);
  REQUIRE(successful.has_value());
  CHECK(successful.value() == 42);
  auto failed = compute(false);
  REQUIRE_FALSE(failed.has_value());
  CHECK(failed.error() == "validation failed");
}

TEST_CASE(
    "Result supports void, identical value/error types and move-only objects") {
  auto successful = validate(true);
  REQUIRE(successful.has_value());
  successful.value();
  auto error = validate(false);
  REQUIRE_FALSE(error.has_value());
  CHECK(error.error() == "validation failed");

  Result<std::string, std::string> value = std::string("value");
  Result<std::string, std::string> failed = failure(std::string("error"));
  REQUIRE(value.has_value());
  REQUIRE_FALSE(failed.has_value());
  CHECK(value->size() == 5);
  CHECK(failed.error() == "error");

  Result<std::unique_ptr<int>> owned = std::make_unique<int>(17);
  auto moved = std::move(owned);
  REQUIRE(moved.has_value());
  CHECK(**moved == 17);
  auto pointer = std::move(moved).value();
  CHECK(*pointer == 17);

  Result<void, std::unique_ptr<int>> owned_error =
      failure(std::make_unique<int>(23));
  auto error_pointer = std::move(owned_error).take_error();
  CHECK(*error_pointer == 23);
}

TEST_CASE("Result owns and destroys only its active alternative") {
  int values = 0, errors = 0;
  {
    Result<Lifetime, Lifetime> successful = Lifetime(values);
    REQUIRE(successful.has_value());
    CHECK(values == 1);
    CHECK(errors == 0);
    auto moved = std::move(successful);
    CHECK(values == 1);
    auto copied = moved;
    CHECK(values == 2);

    Result<Lifetime, Lifetime> failed = failure(Lifetime(errors));
    REQUIRE_FALSE(failed.has_value());
    CHECK(errors == 1);
    CHECK(values == 2);
  }
  CHECK(values == 0);
  CHECK(errors == 0);
}
