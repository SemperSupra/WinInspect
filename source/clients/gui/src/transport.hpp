#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// WinInspect GUI — Named-pipe transport for daemon communication.
// Extracted from gui_main.cpp for testability.

#ifdef _WIN32
#include <windows.h>
#include <atomic>
#include <memory>
#include <string>
#include "viewmodel.hpp"
#include "../viewmodel/pipe_version.hpp"

namespace wininspect_gui {

  /// Named-pipe transport to the WinInspect daemon.
  /// Connects to \\.\pipe\wininspectd with retry logic (3 attempts).
  /// Throws a typed local failure; daemon replies retain their wire identity.
  class PipeTransport : public ITransport
  {
  public:
    bool connected() const { return connected_.load(); }
    void cancel() noexcept { cancelled_.store(true); }

    std::string request(const std::string& json) override
    {
      connected_ = false;
      std::string wire;
      if (!bind_pipe_protocol_version(json, wire)) {
        connected_ = false;
        throw ObservationError(ObservationFailure::InvalidRequest);
      }

      constexpr uint32_t kMaxPipeFrame = 10 * 1024 * 1024;
      if (wire.empty() || wire.size() > kMaxPipeFrame) {
        connected_ = false;
        throw ObservationError(ObservationFailure::InvalidRequest);
      }
      const ULONGLONG deadline = GetTickCount64() + 5000;
      // Only connection establishment may be retried. After the first
      // write, the operation may have run; never replay an uncertain action.
      for (int attempt = 0; attempt < 3 && !cancelled_.load(); ++attempt) {
        HANDLE h = CreateFileW(L"\\\\.\\pipe\\wininspectd",
                               GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
          const DWORD error = GetLastError();
          connected_ = false;
          if (error == ERROR_ACCESS_DENIED)
            throw ObservationError(ObservationFailure::AccessDenied);
          if (attempt < 2)
            Sleep(200);
          continue;
        }
        // Own the pipe before any allocation or exception can leave this
        // scope. In-flight I/O is cancelled/drained by transfer_exact first.
        const std::unique_ptr<void, decltype(&CloseHandle)> pipe(h, &CloseHandle);

        uint32_t len = static_cast<uint32_t>(wire.size());
        const bool sent_header = transfer_exact(h, &len, sizeof(len), true, deadline);
        const bool sent_payload =
            sent_header && transfer_exact(h, wire.data(), wire.size(), true, deadline);
        if (!sent_payload) {
          connected_ = false;
          throw ObservationError(ObservationFailure::OutcomeUnknown);
        }

        uint32_t rlen = 0;
        if (!transfer_exact(h, &rlen, sizeof(rlen), false, deadline) ||
            rlen == 0 || rlen > kMaxPipeFrame) {
          connected_ = false;
          throw ObservationError(ObservationFailure::OutcomeUnknown);
        }

        std::string response(static_cast<std::size_t>(rlen), '\0');
        if (!transfer_exact(h, response.data(), rlen, false, deadline)) {
          connected_ = false;
          throw ObservationError(ObservationFailure::OutcomeUnknown);
        }
        connected_ = true;
        return response;
      }
      connected_ = false;
      throw ObservationError(cancelled_.load() ? ObservationFailure::Cancelled
                                               : ObservationFailure::DaemonUnavailable);
    }

  private:
    // Win32 byte-mode named pipes may split a logical frame across multiple
    // ReadFile/WriteFile calls. Continue on the same connected pipe only;
    // never restart a partially transmitted request on a new connection.
    // A single absolute deadline covers every partial header/body operation.
    // Once a write may have occurred, callers get E_OUTCOME_UNKNOWN; never replay.
    // Cancel and drain the overlapped operation before freeing its buffer/event.
    bool transfer_exact(HANDLE h, void* data, std::size_t count, bool write,
                               ULONGLONG deadline)
    {
      auto* bytes = static_cast<unsigned char*>(data);
      std::size_t done = 0;
      while (done < count) {
        const auto now = GetTickCount64();
        if (cancelled_.load() || now >= deadline)
          return false;
        OVERLAPPED op{};
        op.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!op.hEvent)
          return false;
        DWORD transferred = 0;
        const DWORD step = static_cast<DWORD>(count - done);
        BOOL ok = write ? WriteFile(h, bytes + done, step, &transferred, &op)
                        : ReadFile(h, bytes + done, step, &transferred, &op);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
          DWORD state = WAIT_TIMEOUT;
          while (!cancelled_.load() && GetTickCount64() < deadline) {
            const auto now_wait = GetTickCount64();
            const auto remaining = deadline > now_wait ? deadline - now_wait : 0;
            const DWORD wait = static_cast<DWORD>(remaining > 50 ? 50 : remaining);
            state = WaitForSingleObject(op.hEvent, wait);
            if (state != WAIT_TIMEOUT)
              break;
          }
          if (state == WAIT_OBJECT_0) {
            ok = GetOverlappedResult(h, &op, &transferred, FALSE);
          } else {
            CancelIoEx(h, &op);
            // Windows requires the buffer and OVERLAPPED remain alive until
            // completion, even after requesting cancellation.
            GetOverlappedResult(h, &op, &transferred, TRUE);
            CloseHandle(op.hEvent);
            return false;
          }
        } else if (ok) {
          ok = GetOverlappedResult(h, &op, &transferred, FALSE);
        }
        CloseHandle(op.hEvent);
        if (!ok || transferred == 0 || transferred > step)
          return false;
        done += transferred;
      }
      return true;
    }

    std::atomic<bool> connected_{false};
    std::atomic<bool> cancelled_{false};

  };

} // namespace wininspect_gui
#endif // _WIN32
