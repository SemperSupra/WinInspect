#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Validate the exact native BGR24 BMP contract before exposing captured bytes.
#include "base64.hpp"
#include "capture_layout.hpp"
#include <string_view>

namespace wininspect {
  inline std::optional<std::vector<std::uint8_t>> decode_capture_bmp(
      std::string_view encoded, double width, double height)
  {
    const auto layout = capture_layout(0, 0, width, height);
    if (!layout || encoded.size() != layout->encoded_bytes) return std::nullopt;
    auto bytes = base64::decode_strict(encoded, layout->file_bytes);
    if (!bytes || bytes->size() != layout->file_bytes) return std::nullopt;
    auto read = [&](std::size_t offset, unsigned count) {
      std::uint32_t value = 0;
      for (unsigned i = 0; i < count; ++i)
        value |= static_cast<std::uint32_t>((*bytes)[offset+i]) << (8*i);
      return value;
    };
    // Exact BMP file header and BITMAPINFOHEADER, positive height (bottom-up),
    // one plane, 24 bits, BI_RGB, no palette or trailing data. BI_RGB permits
    // biSizeImage == 0; native DXGI/WARP use that form.
    if (read(0, 2) != 0x4d42 || read(2, 4) != layout->file_bytes ||
        read(6, 4) != 0 || read(10, 4) != capture_bmp_header_bytes ||
        read(14, 4) != 40 || read(18, 4) != layout->width ||
        read(22, 4) != layout->height || read(26, 2) != 1 ||
        read(28, 2) != 24 || read(30, 4) != 0 ||
        (read(34, 4) != 0 && read(34, 4) != layout->pixel_bytes) ||
        read(46, 4) != 0 || read(50, 4) != 0)
      return std::nullopt;
    return bytes;
  }
}
