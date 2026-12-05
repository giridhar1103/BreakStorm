#include "json/json.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace bs::json {

namespace {
const Value kNull;
const std::vector<Value> kEmptyArray;
const std::vector<std::pair<std::string, Value>> kEmptyObject;
constexpr int kMaxDepth = 64;
}  // namespace

bool Value::as_bool(bool def) const { return type_ == Type::Bool ? b_ : def; }

double Value::as_number(double def) const { return type_ == Type::Number ? n_ : def; }

int64_t Value::as_int(int64_t def) const {
  if (type_ != Type::Number || !std::isfinite(n_)) return def;
  if (n_ > 9.2e18 || n_ < -9.2e18) return def;
  return static_cast<int64_t>(n_);
}

std::string_view Value::as_string(std::string_view def) const {
  return type_ == Type::String ? std::string_view(s_) : def;
}

const Value& Value::operator[](size_t i) const {
  if (type_ != Type::Array || i >= arr_.size()) return kNull;
  return arr_[i];
}

const std::vector<Value>& Value::items() const {
  return type_ == Type::Array ? arr_ : kEmptyArray;
}

const Value& Value::operator[](std::string_view key) const {
  if (type_ != Type::Object) return kNull;
  for (const auto& [k, v] : obj_) {
    if (k == key) return v;
  }
  return kNull;
}

const std::vector<std::pair<std::string, Value>>& Value::members() const {
  return type_ == Type::Object ? obj_ : kEmptyObject;
}

bool Value::has(std::string_view key) const {
  if (type_ != Type::Object) return false;
  for (const auto& kv : obj_) {
    if (kv.first == key) return true;
  }
  return false;
}

size_t Value::size() const {
  if (type_ == Type::Array) return arr_.size();
  if (type_ == Type::Object) return obj_.size();
  return 0;
}

class Parser {
 public:
  explicit Parser(std::string_view t) : t_(t) {}

  bool run(Value& out, std::string* err) {
    skip_ws();
    if (!value(out, 0)) return fail_out(err);
    skip_ws();
    if (p_ != t_.size()) {
      why_ = "trailing characters";
      return fail_out(err);
    }
    return true;
  }

 private:
  bool fail_out(std::string* err) {
    if (err) {
      *err = "offset " + std::to_string(p_) + ": " + (why_ ? why_ : "parse error");
    }
    return false;
  }

  bool fail(const char* why) {
    why_ = why;
    return false;
  }

  void skip_ws() {
    while (p_ < t_.size()) {
      char c = t_[p_];
      if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
        ++p_;
      } else {
        break;
      }
    }
  }

  bool literal(std::string_view word) {
    if (t_.substr(p_, word.size()) != word) return fail("bad literal");
    p_ += word.size();
    return true;
  }

  bool value(Value& v, int depth) {
    if (depth > kMaxDepth) return fail("nesting too deep");
    if (p_ >= t_.size()) return fail("unexpected end");
    switch (t_[p_]) {
      case '{': return object(v, depth);
      case '[': return array(v, depth);
      case '"':
        v.type_ = Type::String;
        return string(v.s_);
      case 't':
        v.type_ = Type::Bool;
        v.b_ = true;
        return literal("true");
      case 'f':
        v.type_ = Type::Bool;
        v.b_ = false;
        return literal("false");
      case 'n':
        v.type_ = Type::Null;
        return literal("null");
      default: return number(v);
    }
  }

  bool object(Value& v, int depth) {
    v.type_ = Type::Object;
    ++p_;  // '{'
    skip_ws();
    if (p_ < t_.size() && t_[p_] == '}') {
      ++p_;
      return true;
    }
    for (;;) {
      skip_ws();
      if (p_ >= t_.size() || t_[p_] != '"') return fail("expected key");
      std::string key;
      if (!string(key)) return false;
      skip_ws();
      if (p_ >= t_.size() || t_[p_] != ':') return fail("expected ':'");
      ++p_;
      skip_ws();
      v.obj_.emplace_back(std::move(key), Value{});
      if (!value(v.obj_.back().second, depth + 1)) return false;
      skip_ws();
      if (p_ >= t_.size()) return fail("unterminated object");
      if (t_[p_] == ',') {
        ++p_;
        continue;
      }
      if (t_[p_] == '}') {
        ++p_;
        return true;
      }
      return fail("expected ',' or '}'");
    }
  }

  bool array(Value& v, int depth) {
    v.type_ = Type::Array;
    ++p_;  // '['
    skip_ws();
    if (p_ < t_.size() && t_[p_] == ']') {
      ++p_;
      return true;
    }
    for (;;) {
      skip_ws();
      v.arr_.emplace_back();
      if (!value(v.arr_.back(), depth + 1)) return false;
      skip_ws();
      if (p_ >= t_.size()) return fail("unterminated array");
      if (t_[p_] == ',') {
        ++p_;
        continue;
      }
      if (t_[p_] == ']') {
        ++p_;
        return true;
      }
      return fail("expected ',' or ']'");
    }
  }

  static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  bool hex4(uint32_t& out) {
    if (p_ + 4 > t_.size()) return fail("short \\u escape");
    out = 0;
    for (int i = 0; i < 4; ++i) {
      int h = hexval(t_[p_ + i]);
      if (h < 0) return fail("bad \\u escape");
      out = (out << 4) | static_cast<uint32_t>(h);
    }
    p_ += 4;
    return true;
  }

  static void put_utf8(std::string& s, uint32_t cp) {
    if (cp < 0x80) {
      s.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  bool string(std::string& out) {
    ++p_;  // opening quote
    // Fast path: copy runs without escapes in one go.
    for (;;) {
      size_t start = p_;
      while (p_ < t_.size()) {
        char c = t_[p_];
        if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) break;
        ++p_;
      }
      out.append(t_.data() + start, p_ - start);
      if (p_ >= t_.size()) return fail("unterminated string");
      char c = t_[p_];
      if (c == '"') {
        ++p_;
        return true;
      }
      if (c != '\\') return fail("control character in string");
      ++p_;
      if (p_ >= t_.size()) return fail("unterminated escape");
      char e = t_[p_++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          uint32_t cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (p_ + 2 > t_.size() || t_[p_] != '\\' || t_[p_ + 1] != 'u') {
              return fail("lone high surrogate");
            }
            p_ += 2;
            uint32_t lo = 0;
            if (!hex4(lo)) return false;
            if (lo < 0xDC00 || lo > 0xDFFF) return fail("bad low surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return fail("lone low surrogate");
          }
          put_utf8(out, cp);
          break;
        }
        default: return fail("bad escape");
      }
    }
  }

  bool number(Value& v) {
    size_t start = p_;
    if (p_ < t_.size() && t_[p_] == '-') ++p_;
    if (p_ >= t_.size()) return fail("bad number");
    if (t_[p_] == '0') {
      ++p_;
    } else if (t_[p_] >= '1' && t_[p_] <= '9') {
      while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
    } else {
      return fail("unexpected character");
    }
    if (p_ < t_.size() && t_[p_] == '.') {
      ++p_;
      size_t digits = p_;
      while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
      if (p_ == digits) return fail("bad fraction");
    }
    if (p_ < t_.size() && (t_[p_] == 'e' || t_[p_] == 'E')) {
      ++p_;
      if (p_ < t_.size() && (t_[p_] == '+' || t_[p_] == '-')) ++p_;
      size_t digits = p_;
      while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
      if (p_ == digits) return fail("bad exponent");
    }
    double d = 0;
    auto res = std::from_chars(t_.data() + start, t_.data() + p_, d);
    if (res.ec != std::errc() || res.ptr != t_.data() + p_) return fail("bad number");
    v.type_ = Type::Number;
    v.n_ = d;
    return true;
  }

  std::string_view t_;
  size_t p_ = 0;
  const char* why_ = nullptr;
};

bool parse(std::string_view text, Value& out, std::string* err) {
  out = Value{};
  Parser p(text);
  return p.run(out, err);
}

void append_quoted(std::string& out, std::string_view s) {
  static const char* hex = "0123456789abcdef";
  out.push_back('"');
  for (char c : s) {
    auto u = static_cast<unsigned char>(c);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (u < 0x20) {
          out += "\\u00";
          out.push_back(hex[u >> 4]);
          out.push_back(hex[u & 15]);
        } else {
          out.push_back(c);
        }
    }
  }
  out.push_back('"');
}

void append_number(std::string& out, double v) {
  if (!std::isfinite(v)) {
    out += "null";
    return;
  }
  char buf[64];
  if (v == std::floor(v) && std::fabs(v) < 1e15) {
    auto r = std::to_chars(buf, buf + sizeof buf, static_cast<int64_t>(v));
    out.append(buf, r.ptr);
    return;
  }
  auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::general, 10);
  out.append(buf, r.ptr);
}

}  // namespace bs::json
