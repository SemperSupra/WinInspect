#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Single HTTP/1.x request reader. No pipelining, transfer codings or I/O.
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace wininspectd {
  struct HttpReq {
    std::string method, path, body;
    std::map<std::string, std::string> headers; // ASCII lowercase names
  };
  enum class HttpRead { NeedMore, Complete, Invalid };
  inline constexpr std::size_t http_header_limit = 16 * 1024;
  inline constexpr std::size_t http_body_limit = 1024 * 1024;

  class HttpRequestReader {
  public:
    HttpRead append(std::string_view chunk)
    {
      if (status_ != HttpRead::NeedMore) {
        if (!chunk.empty()) status_ = HttpRead::Invalid;
        return status_;
      }
      if (chunk.size() > http_header_limit + http_body_limit - bytes_.size())
        return fail();
      bytes_.append(chunk);
      if (!header_end_) {
        const auto sep = bytes_.find("\r\n\r\n");
        if (sep == std::string::npos) {
          if (bytes_.size() >= http_header_limit) return fail();
          return status_;
        }
        header_end_ = sep + 4;
        if (header_end_ > http_header_limit || !parse_header(sep)) return fail();
      }
      const auto total = header_end_ + content_length_;
      if (bytes_.size() > total) return fail();
      if (bytes_.size() < total) return status_;
      request_.body = bytes_.substr(header_end_, content_length_);
      status_ = HttpRead::Complete;
      return status_;
    }
    bool take(HttpReq& output)
    {
      if (status_ != HttpRead::Complete) return false;
      output = std::move(request_);
      status_ = HttpRead::Invalid; // single ownership; cannot dispatch twice
      return true;
    }
  private:
    std::string bytes_;
    HttpReq request_;
    HttpRead status_ = HttpRead::NeedMore;
    std::size_t header_end_ = 0, content_length_ = 0;
    HttpRead fail() { return status_ = HttpRead::Invalid; }
    static bool token(char c)
    {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') ||
             std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
    }
    bool parse_header(std::size_t sep)
    {
      const auto eol = bytes_.find("\r\n");
      if (eol == std::string::npos || eol > sep) return false;
      const auto line = std::string_view(bytes_).substr(0, eol);
      const auto first = line.find(' '), last = line.rfind(' ');
      if (first == std::string_view::npos || first == last || first == 0) return false;
      const auto verb = line.substr(0, first), path = line.substr(first + 1, last - first - 1);
      const auto version = line.substr(last + 1);
      if (version != "HTTP/1.1" && version != "HTTP/1.0") return false;
      if (verb != "GET" && verb != "POST" && verb != "OPTIONS") return false;
      if (path.empty() || path.front() != '/' || path.size() > 2048) return false;
      for (unsigned char c : path) if (c <= 0x20 || c >= 0x7f) return false;
      request_.method = std::string(verb);
      request_.path = std::string(path);
      std::size_t pos = eol + 2;
      while (pos < sep) {
        const auto end = bytes_.find("\r\n", pos);
        if (end == std::string::npos || end > sep) return false;
        const auto field = std::string_view(bytes_).substr(pos, end - pos);
        const auto colon = field.find(':');
        if (colon == std::string_view::npos || colon == 0) return false;
        std::string name;
        for (char c : field.substr(0, colon)) {
          if (!token(c)) return false;
          name.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a'-'A')) : c);
        }
        auto value = field.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
        for (unsigned char c : value) if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
        if (!request_.headers.emplace(std::move(name), std::string(value)).second) return false;
        pos = end + 2;
      }
      const auto& headers = request_.headers;
      const auto host = headers.find("host");
      if (version == "HTTP/1.1" && (host == headers.end() || host->second.empty())) return false;
      if (headers.count("transfer-encoding") || headers.count("expect")) return false;
      const auto length = headers.find("content-length");
      if (length != headers.end()) {
        if (length->second.empty()) return false;
        for (char c : length->second) {
          if (c < '0' || c > '9') return false;
          const auto digit = static_cast<std::size_t>(c - '0');
          if (content_length_ > (http_body_limit - digit) / 10) return false;
          content_length_ = content_length_ * 10 + digit;
        }
      }
      if (verb == "POST" && length == headers.end()) return false;
      if (verb != "POST" && content_length_ != 0) return false;
      return true;
    }
  };
}
