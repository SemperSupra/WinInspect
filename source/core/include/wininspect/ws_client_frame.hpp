#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Server-side frame boundary for bounded, unfragmented client messages.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace wininspect {
  inline constexpr std::uint64_t ws_client_payload_limit = 64 * 1024;
  struct WsClientFrame {
    std::uint8_t opcode;
    std::string payload;
  };

  // Read exactly the requested bytes or fail. A failed read consumes this
  // connection's frame boundary; the caller must close, never resume parsing.
  template <typename ReadExact>
  std::optional<WsClientFrame> read_ws_client_frame(ReadExact&& read)
  {
    std::uint8_t header[2]{};
    if (!read(header, sizeof(header))) return std::nullopt;
    const auto opcode = static_cast<std::uint8_t>(header[0] & 0x0f);
    // No extension negotiation or continuation support in this server.
    if ((header[0] & 0xf0) != 0x80 || !(header[1] & 0x80)) return std::nullopt;
    if (opcode != 1 && opcode != 2 && opcode != 8 && opcode != 9 && opcode != 10)
      return std::nullopt;
    const bool control = opcode >= 8;
    const auto length_code = static_cast<std::uint8_t>(header[1] & 0x7f);
    std::uint64_t length = length_code;
    if (control && length_code > 125) return std::nullopt;
    if (length_code == 126 || length_code == 127) {
      std::uint8_t extended[8]{};
      const unsigned count = length_code == 126 ? 2 : 8;
      if (!read(extended, count)) return std::nullopt;
      if (count == 8 && (extended[0] & 0x80)) return std::nullopt;
      length = 0;
      for (unsigned i = 0; i < count; ++i) length = (length << 8) | extended[i];
      if ((count == 2 && length < 126) || (count == 8 && length < 65536))
        return std::nullopt;
    }
    if (length > ws_client_payload_limit || (opcode == 8 && length == 1)) return std::nullopt;
    std::uint8_t mask[4]{};
    if (!read(mask, sizeof(mask))) return std::nullopt;
    std::string payload(static_cast<std::size_t>(length), '\0');
    if (length && !read(reinterpret_cast<std::uint8_t*>(payload.data()), payload.size()))
      return std::nullopt;
    for (std::size_t i = 0; i < payload.size(); ++i)
      payload[i] = static_cast<char>(static_cast<std::uint8_t>(payload[i]) ^ mask[i % 4]);
    return WsClientFrame{opcode, std::move(payload)};
  }
}
