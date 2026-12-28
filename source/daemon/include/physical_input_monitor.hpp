#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Candidate conservative physical-input observer. Native Windows/Wine qualification
// is REQUIRED. An event-loop heartbeat does not detect silently removed hooks.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

namespace wininspectd {

class PhysicalInputMonitor final {
public:
  // Callback runs on the observer thread, never inside a low-level hook.
  // It must be bounded and should only revoke authority, not issue input.
  explicit PhysicalInputMonitor(std::function<void()> revoke);
  ~PhysicalInputMonitor();
  PhysicalInputMonitor(const PhysicalInputMonitor&) = delete;
  PhysicalInputMonitor& operator=(const PhysicalInputMonitor&) = delete;

  // Starts a dedicated thread, installs both hooks, and requires an actual
  // registration receipt before returning true. One start per process.
  [[nodiscard]] bool start();
  void stop();

  // Liveness of the message pump and initial hook installation only.
  // This does NOT prove hooks remain installed after OS silent removal.
  [[nodiscard]] bool healthy() const;
  [[nodiscard]] std::uint64_t physical_events() const {
    return physical_events_.load(std::memory_order_acquire);
  }
  // Last physical event for which the owning thread has completed the
  // revocation callback. Pending events must prevent input admission.
  [[nodiscard]] std::uint64_t processed_events() const {
    return processed_events_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t injected_events() const {
    return injected_events_.load(std::memory_order_acquire);
  }

  // Pure predicate reused by the TCP actuation fence and synthetic tests.
  // Equality is necessary even when the revocation callback has not yet
  // processed an already-observed physical keyboard/mouse event.
  static bool epoch_current(bool armed_at_take, std::uint64_t take_epoch,
                            bool healthy_now, std::uint64_t current_epoch,
                            std::uint64_t processed_epoch) {
    return armed_at_take && healthy_now && take_epoch == current_epoch &&
           current_epoch == processed_epoch;
  }

  static bool physical_keyboard_flags(DWORD flags) {
    return (flags & (LLKHF_INJECTED | LLKHF_LOWER_IL_INJECTED)) == 0;
  }
  static bool physical_mouse_flags(DWORD flags) {
    return (flags & (LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED)) == 0;
  }

private:
  void worker_main();
  static LRESULT CALLBACK keyboard_proc(int code, WPARAM key, LPARAM data);
  static LRESULT CALLBACK mouse_proc(int code, WPARAM message, LPARAM data);

  std::function<void()> revoke_;
  std::thread worker_;
  HANDLE stop_event_ = nullptr;
  HANDLE ready_event_ = nullptr;
  std::atomic<bool> armed_{false};
  std::atomic<std::uint64_t> heartbeat_ms_{0};
  std::atomic<std::uint64_t> physical_events_{0};
  std::atomic<std::uint64_t> processed_events_{0};
  std::atomic<std::uint64_t> injected_events_{0};
  static thread_local PhysicalInputMonitor* thread_owner_;
};

} // namespace wininspectd
#endif // _WIN32
