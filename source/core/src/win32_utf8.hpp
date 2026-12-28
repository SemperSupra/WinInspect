#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Private Win32 text conversion primitive. No protocol, injection,
// clipboard, UIA selector, or authority semantics are defined here.

#ifdef _WIN32
#include <windows.h>
#include <climits>
#include <string>
#include <utility>

namespace wininspect::detail {

  // Convert exactly the supplied UTF-8 bytes. Do not write a terminating
  // wchar_t into a std::wstring sized for len-1 (the old Win32 path did).
  // Reject embedded NUL / malformed UTF-8 rather than silently truncating or
  // changing the intended text target.
  [[nodiscard]] inline bool utf8_to_utf16(const std::string& text,
                                          std::wstring& result)
  {
    result.clear();
    if (text.size() > static_cast<std::size_t>(INT_MAX) ||
        text.find('\0') != std::string::npos)
      return false;
    if (text.empty())
      return true;
    const int size = static_cast<int>(text.size());
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                             text.data(), size, nullptr, 0);
    if (required <= 0)
      return false;
    std::wstring converted(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size,
                            converted.data(), required) != required)
      return false;
    result = std::move(converted);
    return true;
  }

} // namespace wininspect::detail
#endif
