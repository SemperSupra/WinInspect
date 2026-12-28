#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Explicit IPv4 web listener and request admission; no socket side effects.
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "http_request_reader.hpp"
#include "wininspect/base64.hpp"

namespace wininspectd {
  inline bool canonical_ipv4(std::string_view address) {
    unsigned fields = 0;
    while (!address.empty()) {
      const auto split = address.find('.');
      const auto part = address.substr(0, split);
      if (part.empty() || part.size() > 3 || (part.size() > 1 && part.front() == '0')) return false;
      unsigned n = 0;
      for (char c : part) { if (c < '0' || c > '9') return false; n = n * 10 + unsigned(c - '0'); }
      if (n > 255 || ++fields > 4) return false;
      if (split == std::string_view::npos) return fields == 4;
      address.remove_prefix(split + 1);
    }
    return false;
  }
  inline bool valid_web_token(std::string_view token) {
    for (unsigned char c : token) if (c < 33 || c > 126) return false;
    return token.size() <= 4096;
  }
  inline std::optional<std::string> web_bind_ipv4(const std::vector<std::string>& addresses,
                                                   bool tls, std::string_view token) {
    if (addresses.size() != 1 || !valid_web_token(token)) return std::nullopt;
    const auto& address = addresses.front();
    if (!canonical_ipv4(address) || address == "0.0.0.0" || address == "255.255.255.255") return std::nullopt;
    if (address != "127.0.0.1" && (!tls || token.empty())) return std::nullopt;
    return address;
  }
  inline bool web_request_origin(const HttpReq& req, std::string_view bind, int port, bool tls) {
    const auto host = req.headers.find("host");
    if (host == req.headers.end() || port < 1 || port > 65535) return false;
    const std::string authority = std::string(bind) + ":" + std::to_string(port);
    const bool default_port = port == (tls ? 443 : 80);
    const bool local = bind == "127.0.0.1";
    const auto& h = host->second;
    if (h != authority && !(default_port && h == bind) &&
        !(local && (h == "localhost:" + std::to_string(port) || (default_port && h == "localhost")))) return false;
    const auto origin = req.headers.find("origin");
    return origin == req.headers.end() || origin->second == std::string(tls ? "https://" : "http://") + h;
  }
  inline bool http_token_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
      difference |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    return difference == 0;
  }
  inline bool web_bearer_admitted(const HttpReq& req, std::string_view token) {
    if (!valid_web_token(token)) return false;
    if (token.empty()) return true; // only allowed by loopback listener admission
    const auto auth = req.headers.find("authorization");
    return auth != req.headers.end() && auth->second.compare(0, 7, "Bearer ") == 0 &&
           http_token_equal(std::string_view(auth->second).substr(7), token);
  }
  inline std::string lower_http_ascii(std::string value) {
    for (auto& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return value;
  }
  inline bool http_list_token(std::string_view list, std::string_view expected) {
    while (!list.empty()) {
      const auto comma = list.find(',');
      auto part = list.substr(0, comma);
      while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.remove_prefix(1);
      while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.remove_suffix(1);
      if (lower_http_ascii(std::string(part)) == expected) return true;
      if (comma == std::string_view::npos) break;
      list.remove_prefix(comma + 1);
    }
    return false;
  }
  inline bool web_upgrade_admitted(const HttpReq& req) {
    if (req.method != "GET" || req.path != "/api/v1/events" || !req.body.empty()) return false;
    auto get = [&](const char* name) -> std::string {
      const auto found = req.headers.find(name);
      return found == req.headers.end() ? std::string{} : found->second;
    };
    if (!http_list_token(get("connection"), "upgrade") || lower_http_ascii(get("upgrade")) != "websocket" ||
        get("sec-websocket-version") != "13") return false;
    const auto key = wininspect::base64::decode_strict(get("sec-websocket-key"), 16);
    return key && key->size() == 16;
  }
}
