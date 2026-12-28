// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#ifdef _WIN32
#include "pipe.hpp"
#include <windows.h>

namespace wininspectd {

  static bool read_all(HANDLE h, void* buf, DWORD n)
  {
    BYTE* p = (BYTE*)buf;
    DWORD got = 0;
    while (got < n) {
      DWORD r = 0;
      if (!ReadFile(h, p + got, n - got, &r, nullptr))
        return false;
      if (r == 0)
        return false;
      got += r;
    }
    return true;
  }

  static bool write_all(HANDLE h, const void* buf, DWORD n)
  {
    const BYTE* p = (const BYTE*)buf;
    DWORD sent = 0;
    while (sent < n) {
      DWORD w = 0;
      if (!WriteFile(h, p + sent, n - sent, &w, nullptr))
        return false;
      if (w == 0)
        return false;
      sent += w;
    }
    return true;
  }

  bool pipe_read_message(void* hPipeV, PipeMessage& out)
  {
    HANDLE h = (HANDLE)hPipeV;
    std::uint32_t len = 0;
    if (!read_all(h, &len, sizeof(len)))
      return false;
    // Reject an untrusted length before allocating a message buffer.
    if (!valid_pipe_message_size(len))
      return false;
    std::string s;
    s.resize(len);
    if (!read_all(h, s.data(), len))
      return false;
    out.json = std::move(s);
    return true;
  }

  bool pipe_write_message(void* hPipeV, const std::string& json)
  {
    HANDLE h = (HANDLE)hPipeV;
    if (!valid_pipe_message_size(json.size()))
      return false;
    std::uint32_t len = static_cast<std::uint32_t>(json.size());
    if (!write_all(h, &len, sizeof(len)))
      return false;
    return write_all(h, json.data(), len);
  }

} // namespace wininspectd
#endif
