#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wininspect::base64 {

  [[nodiscard]] inline std::vector<uint8_t> decode(std::string_view in)
  {
    static const std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> out;
    std::vector<int> T(256, -1);
    for (int i = 0; i < 64; i++)
      T[static_cast<unsigned char>(alphabet[i])] = i;

    std::uint32_t val = 0;
    int valb = -8;
    for (char c : in) {
      if (T[static_cast<unsigned char>(c)] == -1)
        break;
      val = (val << 6) + static_cast<std::uint32_t>(T[static_cast<unsigned char>(c)]);
      valb += 6;
      if (valb >= 0) {
        out.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
        valb -= 8;
      }
    }
    return out;
  }

  [[nodiscard]] inline std::string encode(const std::vector<uint8_t>& in)
  {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::uint32_t val = 0;
    int valb = -6;
    for (uint8_t c : in) {
      val = (val << 8) + c;
      valb += 8;
      while (valb >= 0) {
        out.push_back(alphabet[(val >> valb) & 0x3F]);
        valb -= 6;
      }
    }
    if (valb > -6)
      out.push_back(alphabet[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4)
      out.push_back('=');
    return out;
  }

  // Canonical padded base64 for new wire consumers. Unlike the legacy decoder,
  // never accept a valid prefix of a malformed payload or allocate beyond limit.
  [[nodiscard]] inline std::optional<std::vector<uint8_t>> decode_strict(
      std::string_view in, std::size_t max_bytes)
  {
    if (in.empty()) return std::vector<uint8_t>{};
    if (in.size() % 4 != 0) return std::nullopt;
    const std::size_t pad = in.back() == '=' ? (in[in.size()-2] == '=' ? 2 : 1) : 0;
    const std::size_t decoded = (in.size() / 4) * 3 - pad;
    if (decoded > max_bytes) return std::nullopt;
    auto digit = [](char c) -> int {
      if (c >= 'A' && c <= 'Z') return c - 'A';
      if (c >= 'a' && c <= 'z') return c - 'a' + 26;
      if (c >= '0' && c <= '9') return c - '0' + 52;
      if (c == '+') return 62;
      if (c == '/') return 63;
      return -1;
    };
    std::vector<uint8_t> out;
    out.reserve(decoded);
    for (std::size_t i = 0; i < in.size(); i += 4) {
      const bool last = i == in.size() - 4;
      const int a = digit(in[i]), b = digit(in[i+1]);
      const int c = last && pad == 2 ? 0 : digit(in[i+2]);
      const int d = last && pad != 0 ? 0 : digit(in[i+3]);
      if (a < 0 || b < 0 || c < 0 || d < 0) return std::nullopt;
      if (last && ((pad == 2 && (b & 15)) || (pad == 1 && (c & 3))))
        return std::nullopt;
      out.push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
      if (!last || pad < 2) out.push_back(static_cast<uint8_t>((b << 4) | (c >> 2)));
      if (!last || pad == 0) out.push_back(static_cast<uint8_t>((c << 6) | d));
    }
    return out;
  }

} // namespace wininspect::base64
