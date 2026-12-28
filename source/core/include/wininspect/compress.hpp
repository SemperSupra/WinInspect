#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Wire-level compression for large responses.
// Uses Windows Compression API (COMPRESS_ALGORITHM_MSZIP = deflate).
// Available on Windows 8+ (our target is Windows 10 0x0A00).
//
// Frame format:
//   If compressed bit (0x80000000) is set in length field:
//     [4B: payload_len | 0x80000000][4B: raw_len][compressed_data]
//   Else (legacy):
//     [4B: plain_len][plain_payload]
//
// Both length words are in network byte order. payload_len includes raw_len.
// Clients opt in with an exact accept_encoding token ("mszip" or "deflate").
// Peers without a matching codec receive an ordinary uncompressed frame.

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace wininspect {

  /// The TCP opt-in token for the configured codec, or empty when unavailable.
  std::string_view compression_encoding() noexcept;

  inline bool compression_available() noexcept { return !compression_encoding().empty(); }

  /// Compress raw bytes using deflate (MSZIP).
  /// Returns empty vector on failure.
  std::vector<uint8_t> compress(const std::vector<uint8_t>& data);

  /// Decompress deflate-compressed bytes.
  /// Returns empty vector on failure (wrong-size buffers, corruption).
  std::vector<uint8_t> decompress(const std::vector<uint8_t>& data, size_t uncompressed_size);

  /// Framing: the MSB of the 4-byte length field signals compression.
  /// Max uncompressed payload is 10MB, which easily fits in 31 bits.
  inline constexpr uint32_t FRAME_COMPRESSED_FLAG = 0x80000000;

  /// Encode a compressed response header after validating both payload lengths.
  constexpr std::array<uint8_t, 8> compressed_frame_header(uint32_t compressed_size,
                                                           uint32_t raw_size) noexcept
  {
    const uint32_t length = (compressed_size + 4) | FRAME_COMPRESSED_FLAG;
    return {static_cast<uint8_t>(length >> 24), static_cast<uint8_t>(length >> 16),
            static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length),
            static_cast<uint8_t>(raw_size >> 24), static_cast<uint8_t>(raw_size >> 16),
            static_cast<uint8_t>(raw_size >> 8), static_cast<uint8_t>(raw_size)};
  }

} // namespace wininspect
