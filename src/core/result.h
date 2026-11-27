#pragma once

#include <string>
#include <utility>
#include <variant>

namespace omikron {

// Load or decode error, with a readable message.
struct Error {
  std::string message;
};

inline Error fail(std::string message) { return Error{std::move(message)}; }

// Value or error (until std::expected, C++23).
template <class T>
class Result {
 public:
  Result(T value) : v_(std::move(value)) {}
  Result(Error error) : v_(std::move(error)) {}

  bool ok() const { return std::holds_alternative<T>(v_); }
  explicit operator bool() const { return ok(); }

  T& value() { return std::get<T>(v_); }
  const T& value() const { return std::get<T>(v_); }
  const std::string& error() const { return std::get<Error>(v_).message; }

 private:
  std::variant<T, Error> v_;
};

}  // namespace omikron
