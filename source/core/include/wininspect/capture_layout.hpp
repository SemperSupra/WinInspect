#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Checked 24-bit uncompressed BMP layout. No OS handles or capture side effects.
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace wininspect {
  // Leave 1 MiB for the response envelope and metrics in the 10 MiB wire frame.
  inline constexpr std::uint64_t capture_base64_budget = 9ULL * 1024 * 1024;
  inline constexpr std::uint64_t capture_bmp_header_bytes = 54;
  struct CaptureLayout {
    std::uint32_t width, height, stride, pixel_bytes, file_bytes, encoded_bytes;
  };

  inline std::optional<CaptureLayout> capture_layout(double left, double top,
                                                     double right, double bottom)
  {
    for (double n : {left, top, right, bottom}) {
      if (!std::isfinite(n) || std::floor(n) != n || n < -2147483648.0 || n > 2147483647.0)
        return std::nullopt;
    }
    const auto w = static_cast<std::int64_t>(right) - static_cast<std::int64_t>(left);
    const auto h = static_cast<std::int64_t>(bottom) - static_cast<std::int64_t>(top);
    if (w <= 0 || h <= 0) return std::nullopt;
    const std::uint64_t raw_limit = (capture_base64_budget / 4) * 3;
    const auto stride = (static_cast<std::uint64_t>(w) * 3 + 3) & ~std::uint64_t{3};
    if (stride > raw_limit - capture_bmp_header_bytes ||
        static_cast<std::uint64_t>(h) > (raw_limit - capture_bmp_header_bytes) / stride)
      return std::nullopt;
    const auto pixels = stride * static_cast<std::uint64_t>(h);
    const auto file = pixels + capture_bmp_header_bytes;
    const auto encoded = ((file + 2) / 3) * 4;
    return CaptureLayout{static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h),
                         static_cast<std::uint32_t>(stride), static_cast<std::uint32_t>(pixels),
                         static_cast<std::uint32_t>(file), static_cast<std::uint32_t>(encoded)};
  }

  // Exact BMP file header for a bottom-up BI_RGB BGR24 image. Pixel bytes and
  // alignment padding start zeroed. Caller supplies only a checked layout.
  inline std::vector<std::uint8_t> blank_capture_bmp(const CaptureLayout& layout)
  {
    std::vector<std::uint8_t> bytes(layout.file_bytes, 0);
    auto put = [&](std::size_t offset, std::uint32_t value, unsigned count) {
      for (unsigned i = 0; i < count; ++i)
        bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
    };
    put(0, 0x4d42, 2);
    put(2, layout.file_bytes, 4);
    put(10, static_cast<std::uint32_t>(capture_bmp_header_bytes), 4);
    put(14, 40, 4);
    put(18, layout.width, 4);
    put(22, layout.height, 4);
    put(26, 1, 2);
    put(28, 24, 2);
    put(34, layout.pixel_bytes, 4);
    return bytes;
  }
}
