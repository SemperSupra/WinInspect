// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// The hook callbacks never block, log keystrokes, inspect targets, or acquire
// ControlManager locks. The message-pump thread separately revokes control.
#include "physical_input_monitor.hpp"

#ifdef _WIN32
#include <utility>

namespace wininspectd {

thread_local PhysicalInputMonitor* PhysicalInputMonitor::thread_owner_ = nullptr;

PhysicalInputMonitor::PhysicalInputMonitor(std::function<void()> revoke)
  : revoke_(std::move(revoke)) {}

PhysicalInputMonitor::~PhysicalInputMonitor() { stop(); }

bool PhysicalInputMonitor::start()
{
  if (worker_.joinable() || stop_event_ || ready_event_)
    return false;
  heartbeat_ms_.store(0, std::memory_order_release);
  armed_.store(false, std::memory_order_release);
  stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!stop_event_ || !ready_event_) {
    stop();
    return false;
  }
  try {
    worker_ = std::thread([this] { worker_main(); });
  } catch (...) {
    stop();
    return false;
  }

  // Do not infer registration from the presence of an observer thread.
  const DWORD wait = WaitForSingleObject(ready_event_, 5000);
  if (wait != WAIT_OBJECT_0 || !armed_.load(std::memory_order_acquire)) {
    stop();
    return false;
  }
  return healthy();
}

void PhysicalInputMonitor::stop()
{
  if (stop_event_)
    SetEvent(stop_event_);
  if (worker_.joinable())
    worker_.join();
  armed_.store(false, std::memory_order_release);
  heartbeat_ms_.store(0, std::memory_order_release);
  if (ready_event_) {
    CloseHandle(ready_event_);
    ready_event_ = nullptr;
  }
  if (stop_event_) {
    CloseHandle(stop_event_);
    stop_event_ = nullptr;
  }
}

bool PhysicalInputMonitor::healthy() const
{
  if (!armed_.load(std::memory_order_acquire))
    return false;
  const auto heartbeat = heartbeat_ms_.load(std::memory_order_acquire);
  const auto now = static_cast<std::uint64_t>(GetTickCount64());
  return heartbeat != 0 && now >= heartbeat && (now - heartbeat) <= 500;
}

LRESULT CALLBACK PhysicalInputMonitor::keyboard_proc(int code, WPARAM key, LPARAM data)
{
  if (code == HC_ACTION && data && thread_owner_) {
    // Key-up and key-down are both relevant for human takeover. No key data
    // or timestamp is stored. Filter *marked* OS-injected events.
    const auto* event = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
    if (physical_keyboard_flags(event->flags))
      thread_owner_->physical_events_.fetch_add(1, std::memory_order_relaxed);
    else
      thread_owner_->injected_events_.fetch_add(1, std::memory_order_relaxed);
  }
  return CallNextHookEx(nullptr, code, key, data);
}

LRESULT CALLBACK PhysicalInputMonitor::mouse_proc(int code, WPARAM message, LPARAM data)
{
  if (code == HC_ACTION && data && thread_owner_) {
    const auto* event = reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
    if (physical_mouse_flags(event->flags))
      thread_owner_->physical_events_.fetch_add(1, std::memory_order_relaxed);
    else
      thread_owner_->injected_events_.fetch_add(1, std::memory_order_relaxed);
  }
  return CallNextHookEx(nullptr, code, message, data);
}

void PhysicalInputMonitor::worker_main()
{
  thread_owner_ = this;
  // Force creation of the message queue before installing process-wide hooks.
  MSG msg = {};
  PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

  const HINSTANCE module = GetModuleHandleW(nullptr);
  HHOOK keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, &keyboard_proc, module, 0);
  HHOOK mouse = SetWindowsHookExW(WH_MOUSE_LL, &mouse_proc, module, 0);

  const bool installed = keyboard != nullptr && mouse != nullptr;
  armed_.store(installed, std::memory_order_release);
  if (installed)
    heartbeat_ms_.store(static_cast<std::uint64_t>(GetTickCount64()),
                        std::memory_order_release);
  SetEvent(ready_event_);

  bool unexpected_exit = !installed;
  if (installed) {
    auto delivered = physical_events_.load(std::memory_order_acquire);
    for (;;) {
      const DWORD wait = MsgWaitForMultipleObjectsEx(
          1, &stop_event_, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      if (wait == WAIT_OBJECT_0) {
        unexpected_exit = false;
        break;
      }
      if (wait == WAIT_FAILED) {
        unexpected_exit = true;
        break;
      }
      if (wait == WAIT_OBJECT_0 + 1) {
        bool got_quit = false;
        // Bound each dispatch batch: sustained synthetic input must not
        // starve the heartbeat or delayed physical-revocation notification.
        unsigned drained = 0;
        while (drained++ < 256 &&
               PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
          if (msg.message == WM_QUIT) {
            got_quit = true;
            break;
          }
          TranslateMessage(&msg);
          DispatchMessageW(&msg);
        }
        if (got_quit) {
          unexpected_exit = true;
          break;
        }
      }

      // Only the dedicated owner thread calls the potentially blocking
      // ControlManager callback. Never call it from within either hook.
      const auto observed = physical_events_.load(std::memory_order_acquire);
      if (observed != delivered) {
        try {
          if (revoke_)
            revoke_();
        } catch (...) {
          unexpected_exit = true;
          break;
        }
        // Never acknowledge an event before the revocation action returns.
        // An RPC sees event_count > processed_count during delayed takeover.
        delivered = observed;
        processed_events_.store(delivered, std::memory_order_release);
      }
      heartbeat_ms_.store(static_cast<std::uint64_t>(GetTickCount64()),
                          std::memory_order_release);
    }
  }

  // From this point, no subsequent trusted input should be admitted.
  armed_.store(false, std::memory_order_release);
  if (mouse)
    UnhookWindowsHookEx(mouse);
  if (keyboard)
    UnhookWindowsHookEx(keyboard);
  thread_owner_ = nullptr;
  heartbeat_ms_.store(0, std::memory_order_release);
  if (unexpected_exit) {
    try {
      if (revoke_)
        revoke_();
    } catch (...) {
      // Failure is still observable through healthy() == false.
    }
  }
}

} // namespace wininspectd
#endif
