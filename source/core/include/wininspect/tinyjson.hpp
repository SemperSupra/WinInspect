#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace wininspect::json {

  struct Value;
  using Object = std::map<std::string, Value>;
  using Array = std::vector<Value>;
  using Null = std::monostate;

  struct Value : std::variant<Null, bool, double, std::string, Array, Object>
  {
    using variant::variant;

    bool is_null() const { return std::holds_alternative<Null>(*this); }
    bool is_bool() const { return std::holds_alternative<bool>(*this); }
    bool is_num() const { return std::holds_alternative<double>(*this); }
    bool is_str() const { return std::holds_alternative<std::string>(*this); }
    bool is_arr() const { return std::holds_alternative<Array>(*this); }
    bool is_obj() const { return std::holds_alternative<Object>(*this); }

    const Object& as_obj() const { return std::get<Object>(*this); }
    const Array& as_arr() const { return std::get<Array>(*this); }
    const std::string& as_str() const { return std::get<std::string>(*this); }
    double as_num() const { return std::get<double>(*this); }
    bool as_bool() const { return std::get<bool>(*this); }

    Object& obj() { return std::get<Object>(*this); }
    Array& arr() { return std::get<Array>(*this); }
    std::string& str() { return std::get<std::string>(*this); }
  };

  class ParseError : public std::runtime_error
  {
  public:
    using std::runtime_error::runtime_error;
  };

  class Parser
  {
  public:
    explicit Parser(std::string_view s) : s_(s) {}

    Value parse()
    {
      skip_ws();
      Value v = parse_value(0);
      skip_ws();
      if (i_ != s_.size())
        throw ParseError("trailing characters");
      return v;
    }

  private:
    std::string_view s_;
    size_t i_ = 0;

    void skip_ws()
    {
      while (i_ < s_.size() &&
             (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\r' || s_[i_] == '\n'))
        i_++;
    }

    char peek() const
    {
      if (i_ >= s_.size())
        return '\0';
      return s_[i_];
    }

    char get()
    {
      if (i_ >= s_.size())
        throw ParseError("unexpected end");
      return s_[i_++];
    }

    static constexpr unsigned max_depth = 256;
    static bool digit(char c) { return c >= '0' && c <= '9'; }

    Value parse_value(unsigned depth)
    {
      char c = peek();
      if (c == '{' || c == '[') {
        if (depth >= max_depth)
          throw ParseError("JSON nesting exceeds limit");
        return c == '{' ? parse_object(depth + 1) : parse_array(depth + 1);
      }
      if (c == '"')
        return parse_string();
      if (c == 't')
        return parse_true();
      if (c == 'f')
        return parse_false();
      if (c == 'n')
        return parse_null();
      if (c == '-' || digit(c))
        return parse_number();
      throw ParseError("invalid value");
    }

    Value parse_object(unsigned depth)
    {
      Object obj;
      get(); // {
      skip_ws();
      if (peek() == '}') {
        get();
        return obj;
      }
      while (true) {
        skip_ws();
        if (peek() != '"')
          throw ParseError("expected string key");
        std::string key = std::get<std::string>(parse_string());
        skip_ws();
        if (get() != ':')
          throw ParseError("expected ':'");
        skip_ws();
        if (obj.count(key))
          throw ParseError("duplicate object member");
        obj.emplace(std::move(key), parse_value(depth));
        skip_ws();
        char c = get();
        if (c == '}')
          break;
        if (c != ',')
          throw ParseError("expected ',' or '}'");
        skip_ws();
      }
      return obj;
    }

    Value parse_array(unsigned depth)
    {
      Array arr;
      get(); // [
      skip_ws();
      if (peek() == ']') {
        get();
        return arr;
      }
      while (true) {
        skip_ws();
        arr.push_back(parse_value(depth));
        skip_ws();
        char c = get();
        if (c == ']')
          break;
        if (c != ',')
          throw ParseError("expected ',' or ']'");
        skip_ws();
      }
      return arr;
    }

    static int hexval(char c)
    {
      if (c >= '0' && c <= '9')
        return c - '0';
      if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
      if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
      return -1;
    }

    std::uint32_t read_hex4()
    {
      std::uint32_t value = 0;
      for (unsigned i = 0; i < 4; ++i) {
        const int h = hexval(get());
        if (h < 0) throw ParseError("bad unicode escape");
        value = (value << 4) | static_cast<unsigned>(h);
      }
      return value;
    }

    static void append_utf8(std::string& out, std::uint32_t code)
    {
      if (code < 0x80) {
        out.push_back(static_cast<char>(code));
      } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
      } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
      } else {
        out.push_back(static_cast<char>(0xf0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
      }
    }

    void read_raw_utf8(std::string& out, unsigned char first)
    {
      unsigned remaining;
      std::uint32_t code, minimum;
      if (first >= 0xc2 && first <= 0xdf) {
        remaining = 1; code = first & 0x1f; minimum = 0x80;
      } else if (first >= 0xe0 && first <= 0xef) {
        remaining = 2; code = first & 0x0f; minimum = 0x800;
      } else if (first >= 0xf0 && first <= 0xf4) {
        remaining = 3; code = first & 0x07; minimum = 0x10000;
      } else {
        throw ParseError("invalid UTF-8 lead byte");
      }
      while (remaining--) {
        const auto next = static_cast<unsigned char>(get());
        if ((next & 0xc0) != 0x80) throw ParseError("invalid UTF-8 continuation");
        code = (code << 6) | (next & 0x3f);
      }
      if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
        throw ParseError("invalid UTF-8 scalar");
      append_utf8(out, code);
    }

    Value parse_string()
    {
      std::string out;
      if (get() != '"')
        throw ParseError("expected '\"'");
      while (true) {
        char c = get();
        if (c == '"')
          break;
        if (c == '\\') {
          char e = get();
          switch (e) {
          case '"':
            out.push_back('"');
            break;
          case '\\':
            out.push_back('\\');
            break;
          case '/':
            out.push_back('/');
            break;
          case 'b':
            out.push_back('\b');
            break;
          case 'f':
            out.push_back('\f');
            break;
          case 'n':
            out.push_back('\n');
            break;
          case 'r':
            out.push_back('\r');
            break;
          case 't':
            out.push_back('\t');
            break;
          case 'u': {
            std::uint32_t code = read_hex4();
            if (code >= 0xd800 && code <= 0xdbff) {
              if (get() != '\\' || get() != 'u')
                throw ParseError("missing low surrogate");
              const auto low = read_hex4();
              if (low < 0xdc00 || low > 0xdfff)
                throw ParseError("invalid low surrogate");
              code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
            } else if (code >= 0xdc00 && code <= 0xdfff) {
              throw ParseError("unpaired low surrogate");
            }
            append_utf8(out, code);
            break;
          }
          default:
            throw ParseError("bad escape");
          }
        }
        else {
          const auto byte = static_cast<unsigned char>(c);
          if (byte < 0x20) throw ParseError("unescaped control in string");
          if (byte < 0x80) out.push_back(c);
          else read_raw_utf8(out, byte);
        }
      }
      return out;
    }

    Value parse_true()
    {
      if (s_.substr(i_, 4) != "true")
        throw ParseError("expected true");
      i_ += 4;
      return true;
    }

    Value parse_false()
    {
      if (s_.substr(i_, 5) != "false")
        throw ParseError("expected false");
      i_ += 5;
      return false;
    }

    Value parse_null()
    {
      if (s_.substr(i_, 4) != "null")
        throw ParseError("expected null");
      i_ += 4;
      return Null{};
    }

    Value parse_number()
    {
      size_t start = i_;
      if (peek() == '-')
        get();
      if (peek() == '0')
        get();
      else {
        if (!digit(peek()))
          throw ParseError("bad number");
        while (digit(peek()))
          get();
      }
      if (peek() == '.') {
        get();
        if (!digit(peek()))
          throw ParseError("bad number");
        while (digit(peek()))
          get();
      }
      if (peek() == 'e' || peek() == 'E') {
        get();
        if (peek() == '+' || peek() == '-')
          get();
        if (!digit(peek()))
          throw ParseError("bad number");
        while (digit(peek()))
          get();
      }
      double v = 0;
      const auto* begin = s_.data() + start;
      const auto* end = s_.data() + i_;
      const auto converted = std::from_chars(begin, end, v, std::chars_format::general);
      if (converted.ec != std::errc{} || converted.ptr != end || !std::isfinite(v))
        throw ParseError("number out of range or invalid");
      return v;
    }
  };

  inline Value parse(std::string_view s)
  {
    return Parser(s).parse();
  }

  // Stable serializer: object keys sorted (std::map does that), minimal
  // formatting.
  inline void dump_string(std::string& out, const std::string& s)
  {
    out.push_back('"');
    for (unsigned char c : s) {
      switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[7];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        }
        else
          out.push_back((char)c);
      }
    }
    out.push_back('"');
  }

  inline void dump(std::string& out, const Value& v);

  inline void dump_obj(std::string& out, const Object& o)
  {
    out.push_back('{');
    bool first = true;
    for (const auto& [k, val] : o) {
      if (!first)
        out.push_back(',');
      first = false;
      dump_string(out, k);
      out.push_back(':');
      dump(out, val);
    }
    out.push_back('}');
  }

  inline void dump_arr(std::string& out, const Array& a)
  {
    out.push_back('[');
    bool first = true;
    for (const auto& v : a) {
      if (!first)
        out.push_back(',');
      first = false;
      dump(out, v);
    }
    out.push_back(']');
  }

  inline void dump(std::string& out, const Value& v)
  {
    if (std::holds_alternative<Null>(v)) {
      out += "null";
      return;
    }
    if (std::holds_alternative<bool>(v)) {
      out += (std::get<bool>(v) ? "true" : "false");
      return;
    }
    if (std::holds_alternative<double>(v)) {
      // deterministic-ish formatting: use std::to_string then trim
      std::string s = std::to_string(std::get<double>(v));
      // trim trailing zeros
      while (s.size() > 1 && s.find('.') != std::string::npos && s.back() == '0')
        s.pop_back();
      if (!s.empty() && s.back() == '.')
        s.pop_back();
      out += s;
      return;
    }
    if (std::holds_alternative<std::string>(v)) {
      dump_string(out, std::get<std::string>(v));
      return;
    }
    if (std::holds_alternative<Array>(v)) {
      dump_arr(out, std::get<Array>(v));
      return;
    }
    dump_obj(out, std::get<Object>(v));
  }

  inline std::string dumps(const Value& v)
  {
    std::string out;
    dump(out, v);
    return out;
  }

} // namespace wininspect::json
