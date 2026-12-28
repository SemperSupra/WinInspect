#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Private product-side, read-only WinEvent source. No target identity or
// actuation. The same Win32 interface is available under Windows and Wine;
// registration alone does NOT establish cross-runtime delivery parity.
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wininspect {

struct ObserverFrame
{
  std::uint64_t sequence = 0;
  std::string kind;
};

struct ObserverPoll
{
  std::string status; // observed, idle, gap, stale_source, unsupported, invalid_cursor
  std::uint64_t next_sequence = 0;
  std::vector<ObserverFrame> events;
};

// A stream and its resume offset must be observed atomically across stop/restart.
struct ObserverOpenCursor
{
  std::string stream;
  std::uint64_t after_sequence = 0;
};

// Exactly one process-local native source, shared by per-client CoreEngines.
// No caller-supplied HWND, PID, process filter, action or target reference.
class ObserverService
{
public:
  ObserverService() = default;
  ~ObserverService();

  ObserverService(const ObserverService&) = delete;
  ObserverService& operator=(const ObserverService&) = delete;

  // Opt-in at daemon startup. Returns false when hooks/RNG are unavailable.
  bool start();
  void stop();

  bool running() const;
  std::string stream() const;
  std::uint64_t latest_sequence() const;
  ObserverOpenCursor open_cursor() const;
  ObserverPoll poll(const std::string& expected_stream, std::uint64_t after,
                    std::size_t max_events) const;

  // Called only from the registered WinEvent message-pump callback.
  void record_event(const char* canonical_kind);

#ifdef WININSPECT_TEST_HOOKS
  // Test-only deterministic source; never compiled into production core.
  void begin_synthetic(const std::string& trusted_generation);
#endif

private:
  void pump();

  static constexpr std::size_t capacity_ = 128;
  mutable std::mutex mu_;
  std::condition_variable ready_cv_;
  std::thread worker_;
  void* stop_handle_ = nullptr; // Windows HANDLE, opaque outside the implementation
  bool ready_ = false;
  bool running_ = false;
  std::string stream_;
  std::uint64_t first_sequence_ = 1;
  std::uint64_t next_sequence_ = 1;
  std::deque<ObserverFrame> events_;
};

} // namespace wininspect
