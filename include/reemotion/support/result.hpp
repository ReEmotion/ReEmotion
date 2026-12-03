#pragma once

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

namespace reemotion {

// Default error for APIs without a domain-specific error record.
struct Error {
  std::error_code code;
  std::string message;
};

template <class E> struct Failure {
  E error;
};

// An explicit error wrapper keeps Result<T, T> unambiguous.
template <class E> [[nodiscard]] Failure<std::decay_t<E>> failure(E &&error) {
  return {std::forward<E>(error)};
}

namespace detail {
[[noreturn]] inline void
result_contract_violation(const char *message) noexcept {
  std::fputs(message, stderr);
  std::fputc('\n', stderr);
  std::abort();
}
} // namespace detail

// Expected-like success/error storage with explicit propagation, no exceptions
// or RTTI. Wrong-arm access is a programming error in every build
// configuration.
template <class T, class E = Error> class [[nodiscard]] Result {
  static_assert(std::is_object_v<T> && !std::is_const_v<T>);
  static_assert(std::is_object_v<E> && !std::is_const_v<E>);

public:
  using value_type = T;
  using error_type = E;

  Result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}
  Result(Failure<E> error)
      : storage_(std::in_place_index<1>, std::move(error.error)) {}

  [[nodiscard]] bool has_value() const noexcept {
    return storage_.index() == 0;
  }
  explicit operator bool() const noexcept { return has_value(); }

  [[nodiscard]] T &value() & noexcept { return get<0>(); }
  [[nodiscard]] const T &value() const & noexcept { return get<0>(); }
  [[nodiscard]] T &&value() && noexcept { return std::move(get<0>()); }
  [[nodiscard]] const T &&value() const && noexcept {
    return std::move(get<0>());
  }

  [[nodiscard]] E &error() & noexcept { return get<1>(); }
  [[nodiscard]] const E &error() const & noexcept { return get<1>(); }
  [[nodiscard]] E &&error() && noexcept { return std::move(get<1>()); }
  [[nodiscard]] const E &&error() const && noexcept {
    return std::move(get<1>());
  }
  // Moving an error transfers its payload, not the Result's alternative tag.
  // Propagators consume the rvalue and must not treat it as a new success.
  [[nodiscard]] E take_error() && { return std::move(get<1>()); }

  [[nodiscard]] T &operator*() & noexcept { return value(); }
  [[nodiscard]] const T &operator*() const & noexcept { return value(); }
  [[nodiscard]] T &&operator*() && noexcept { return std::move(*this).value(); }
  [[nodiscard]] const T &&operator*() const && noexcept {
    return std::move(*this).value();
  }
  [[nodiscard]] T *operator->() noexcept { return std::addressof(value()); }
  [[nodiscard]] const T *operator->() const noexcept {
    return std::addressof(value());
  }

private:
  template <std::size_t I> decltype(auto) get() noexcept {
    // Index-based access also supports T==E. get_if permits an explicit fatal
    // contract check without invoking a throwing std::get on the wrong arm.
    auto *item = std::get_if<I>(&storage_);
    if (!item)
      detail::result_contract_violation(
          "Result: accessed inactive value/error");
    return (*item);
  }

  template <std::size_t I> decltype(auto) get() const noexcept {
    const auto *item = std::get_if<I>(&storage_);
    if (!item)
      detail::result_contract_violation(
          "Result: accessed inactive value/error");
    return (*item);
  }

  std::variant<T, E> storage_;
};

template <class E> class [[nodiscard]] Result<void, E> {
  static_assert(std::is_object_v<E> && !std::is_const_v<E>);

public:
  using value_type = void;
  using error_type = E;

  Result() : storage_(std::in_place_index<0>) {}
  Result(Failure<E> error)
      : storage_(std::in_place_index<1>, std::move(error.error)) {}

  [[nodiscard]] bool has_value() const noexcept {
    return storage_.index() == 0;
  }
  explicit operator bool() const noexcept { return has_value(); }
  void value() const noexcept {
    if (!has_value())
      detail::result_contract_violation("Result<void>: accessed failed result");
  }

  [[nodiscard]] E &error() & noexcept { return get_error(); }
  [[nodiscard]] const E &error() const & noexcept { return get_error(); }
  [[nodiscard]] E &&error() && noexcept { return std::move(get_error()); }
  [[nodiscard]] const E &&error() const && noexcept {
    return std::move(get_error());
  }
  [[nodiscard]] E take_error() && { return std::move(get_error()); }

private:
  E &get_error() noexcept {
    auto *item = std::get_if<1>(&storage_);
    if (!item)
      detail::result_contract_violation(
          "Result<void>: accessed successful result's error");
    return *item;
  }
  const E &get_error() const noexcept {
    const auto *item = std::get_if<1>(&storage_);
    if (!item)
      detail::result_contract_violation(
          "Result<void>: accessed successful result's error");
    return *item;
  }
  std::variant<std::monostate, E> storage_;
};

} // namespace reemotion
