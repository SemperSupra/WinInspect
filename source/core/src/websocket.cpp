// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/websocket.hpp"
#include "wininspect/ws_client_frame.hpp"
#include "wininspect/tls.hpp"
#include <sstream>
#include <cstring>
#include <array>
#include <algorithm>

#ifndef _WIN32
#include <sys/socket.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace wininspect {

  // ── SHA-1 (Minimal, for WebSocket accept key) ───────────────────────────────

  // WebSocket requires SHA-1 for the accept key computation.
  // We use BCrypt on Windows.
  static std::vector<uint8_t> sha1(const std::vector<uint8_t>& data)
  {
#ifdef _WIN32
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) < 0)
      return {};
    std::array<uint8_t, 20> digest{};
    const auto status = BCryptHash(hAlg, nullptr, 0, (PUCHAR)data.data(),
                                   static_cast<ULONG>(data.size()), digest.data(),
                                   static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (status < 0) return {};
    return std::vector<uint8_t>(digest.begin(), digest.end());
#else
    (void)data;
    return {};
#endif
  }

  // ── Base64 Encoding ─────────────────────────────────────────────────────────

  static const char b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                  "abcdefghijklmnopqrstuvwxyz0123456789+/";

  static std::string base64_encode(const std::vector<uint8_t>& data)
  {
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
      uint32_t b = ((uint32_t)data[i] << 16) |
                   ((i + 1 < data.size() ? (uint32_t)data[i + 1] : 0) << 8) |
                   (i + 2 < data.size() ? (uint32_t)data[i + 2] : 0);
      out += b64_table[(b >> 18) & 0x3F];
      out += b64_table[(b >> 12) & 0x3F];
      out += (i + 1 < data.size()) ? b64_table[(b >> 6) & 0x3F] : '=';
      out += (i + 2 < data.size()) ? b64_table[b & 0x3F] : '=';
    }
    return out;
  }

  // ── WebSocket Accept Key ────────────────────────────────────────────────────

  std::string ws_accept_key(const std::string& key)
  {
    // Magic GUID defined by RFC 6455
    const std::string magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = key + magic;
    std::vector<uint8_t> data(combined.begin(), combined.end());
    auto hash = sha1(data);
    return base64_encode(hash);
  }

  // ── Upgrade Response ────────────────────────────────────────────────────────

  std::string ws_upgrade_response(const std::string& key)
  {
    auto accept = ws_accept_key(key);
    if (accept.size() != 28) return {}; // never issue 101 with an invalid digest
    std::ostringstream ss;
    ss << "HTTP/1.1 101 Switching Protocols\r\n"
       << "Upgrade: websocket\r\n"
       << "Connection: Upgrade\r\n"
       << "Sec-WebSocket-Accept: " << accept << "\r\n"
       << "\r\n";
    return ss.str();
  }

  // ── Upgrade Check ───────────────────────────────────────────────────────────

  bool ws_is_upgrade(const std::string& method, const std::string& connection_hdr,
                     const std::string& upgrade_hdr)
  {
    // Normalize headers — WebSocket check should be case-insensitive
    auto lower = [](std::string s) {
      for (auto& c : s)
        if (c >= 'A' && c <= 'Z')
          c += 32;
      return s;
    };
    return method == "GET" && lower(connection_hdr).find("upgrade") != std::string::npos &&
           lower(upgrade_hdr).find("websocket") != std::string::npos;
  }

  // ── Frame Encoding ──────────────────────────────────────────────────────────

  std::vector<uint8_t> ws_encode_frame(WsOpcode opcode, const std::string& payload)
  {
    std::vector<uint8_t> frame;

    // FIN + opcode
    frame.push_back((uint8_t)(0x80 | (uint8_t)opcode));

    // Payload length
    if (payload.size() < 126) {
      frame.push_back((uint8_t)payload.size());
    }
    else if (payload.size() <= 0xFFFF) {
      frame.push_back(126);
      frame.push_back((uint8_t)(payload.size() >> 8));
      frame.push_back((uint8_t)(payload.size() & 0xFF));
    }
    else {
      frame.push_back(127);
      uint64_t len = payload.size();
      for (int i = 7; i >= 0; i--)
        frame.push_back((uint8_t)(len >> (i * 8)));
    }

    // Payload (unmasked — server to client)
    frame.insert(frame.end(), payload.begin(), payload.end());

    return frame;
  }

  // ── Send Frame ──────────────────────────────────────────────────────────────

  static bool valid_server_payload(WsOpcode opcode, const std::string& payload)
  {
    const auto op = static_cast<uint8_t>(opcode);
    return payload.size() <= 10 * 1024 * 1024 &&
           (op == 1 || op == 2 || ((op == 8 || op == 9 || op == 10) && payload.size() <= 125)) &&
           !(op == 8 && payload.size() == 1);
  }

  bool ws_send_frame(SOCKET s, WsOpcode opcode, const std::string& payload)
  {
    if (!valid_server_payload(opcode, payload)) return false;
    const auto frame = ws_encode_frame(opcode, payload);
    std::size_t sent = 0;
    while (sent < frame.size()) {
      const auto count = static_cast<int>((std::min)(frame.size() - sent, std::size_t{65536}));
      const auto n = ::send(s, reinterpret_cast<const char*>(frame.data() + sent), count, 0);
      if (n <= 0) return false;
      sent += static_cast<std::size_t>(n);
    }
    return true;
  }

  // ── Receive Frame ───────────────────────────────────────────────────────────

  static bool plain_recv_exact(SOCKET s, std::uint8_t* dest, std::size_t count)
  {
    while (count) {
      const auto wanted = static_cast<int>((std::min)(count, std::size_t{65536}));
      const auto n = ::recv(s, reinterpret_cast<char*>(dest), wanted, 0);
      if (n <= 0) return false;
      dest += n;
      count -= static_cast<std::size_t>(n);
    }
    return true;
  }

  std::string ws_recv_frame(SOCKET s, WsOpcode& opcode_out)
  {
    return ws_recv_frame(s, opcode_out, nullptr);
  }

  // ── TLS-aware variants ──────────────────────────────────────────────────────

  bool ws_send_frame(SOCKET s, WsOpcode opcode, const std::string& payload, TlsSession* tls)
  {
    if (!tls) return ws_send_frame(s, opcode, payload);
    // An explicitly selected TLS connection never downgrades to plaintext.
    if (!tls->is_initialized() || !valid_server_payload(opcode, payload)) return false;
    return tls->send(static_cast<uintptr_t>(s), ws_encode_frame(opcode, payload));
  }

  std::string ws_recv_frame(SOCKET s, WsOpcode& opcode_out, TlsSession* tls)
  {
    // Existing callers stop on Close. Use that terminal sentinel on framing
    // loss too; an empty valid text/control payload retains its actual opcode.
    opcode_out = WsOpcode::Close;
    if (tls && !tls->is_initialized()) return {};
    auto frame = read_ws_client_frame([&](std::uint8_t* dest, std::size_t count) {
      if (tls) {
        // recv(vector) could consume bytes belonging to the next field/frame.
        return tls->recv_exact(static_cast<uintptr_t>(s), dest, static_cast<std::uint32_t>(count));
      }
      return plain_recv_exact(s, dest, count);
    });
    if (!frame) return {};
    opcode_out = static_cast<WsOpcode>(frame->opcode);
    return std::move(frame->payload);
  }

  bool ws_send_frame_until(SOCKET s, WsOpcode opcode, const std::string& payload,
                           TlsSession* tls, IoDeadline deadline)
  {
    if (!valid_server_payload(opcode, payload) || IoClock::now() >= deadline) return false;
    const auto frame = ws_encode_frame(opcode, payload);
    if (tls) return tls->is_initialized() && tls->set_io_deadline(static_cast<uintptr_t>(s), deadline) &&
                    tls->send(static_cast<uintptr_t>(s), frame);
    return io_write_all(s, frame.data(), frame.size(), deadline);
  }

  std::string ws_recv_frame_until(SOCKET s, WsOpcode& opcode_out,
                                  TlsSession* tls, IoDeadline deadline)
  {
    opcode_out = WsOpcode::Close;
    if (tls && (!tls->is_initialized() ||
        !tls->set_io_deadline(static_cast<uintptr_t>(s), deadline))) return {};
    auto frame = read_ws_client_frame([&](std::uint8_t* dest, std::size_t count) {
      return tls ? tls->recv_exact(static_cast<uintptr_t>(s), dest, static_cast<std::uint32_t>(count))
                 : io_read_exact(s, dest, count, deadline);
    });
    if (!frame || IoClock::now() >= deadline) return {};
    opcode_out = static_cast<WsOpcode>(frame->opcode);
    return std::move(frame->payload);
  }

} // namespace wininspect
