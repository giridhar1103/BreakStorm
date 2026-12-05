// Small JSON DOM used for OpenRTB requests and the campaign catalog.
// Strict RFC 8259 parsing with a nesting limit. Not built for huge
// documents; request bodies here are a few KB.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bs::json {

enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };

class Value {
 public:
  Value() = default;

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_bool() const { return type_ == Type::Bool; }
  bool is_number() const { return type_ == Type::Number; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }

  bool as_bool(bool def = false) const;
  double as_number(double def = 0.0) const;
  int64_t as_int(int64_t def = 0) const;
  std::string_view as_string(std::string_view def = {}) const;

  // Array access. Out of range or wrong type returns a shared null value.
  const Value& operator[](size_t i) const;
  const Value& operator[](int i) const { return i < 0 ? (*this)[size_t{0} - 1] : (*this)[static_cast<size_t>(i)]; }
  const std::vector<Value>& items() const;

  // Object access. Missing key or wrong type returns a shared null value.
  const Value& operator[](std::string_view key) const;
  const Value& operator[](const char* key) const { return (*this)[std::string_view(key)]; }
  const std::vector<std::pair<std::string, Value>>& members() const;
  bool has(std::string_view key) const;

  size_t size() const;

 private:
  friend class Parser;
  Type type_ = Type::Null;
  bool b_ = false;
  double n_ = 0.0;
  std::string s_;
  std::vector<Value> arr_;
  std::vector<std::pair<std::string, Value>> obj_;
};

// Parses text into out. On failure returns false and fills err with the
// byte offset and reason.
bool parse(std::string_view text, Value& out, std::string* err = nullptr);

// Appends s to out as a quoted, escaped JSON string.
void append_quoted(std::string& out, std::string_view s);

// Appends a number without trailing noise (integers print without ".0").
void append_number(std::string& out, double v);

}  // namespace bs::json
