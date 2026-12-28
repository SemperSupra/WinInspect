// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
#include "wininspect/observer.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace wininspect {
namespace {
#ifdef _WIN32
std::atomic<ObserverService*> active_observer{nullptr};

void CALLBACK on_win_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object_id,
                           LONG child_id, DWORD, DWORD)
{
  // No HWND, PID, title, coordinates, paths or process content is retained.
  if (!hwnd || object_id != OBJID_WINDOW || child_id != CHILDID_SELF)
    return;
  const char* kind = nullptr;
  switch (event) {
  case EVENT_OBJECT_CREATE:         kind = "window.created"; break;
  case EVENT_OBJECT_SHOW:           kind = "window.shown"; break;
  case EVENT_OBJECT_HIDE:           kind = "window.hidden"; break;
  case EVENT_OBJECT_DESTROY:        kind = "window.destroyed"; break;
  case EVENT_OBJECT_LOCATIONCHANGE: kind = "window.location_changed"; break;
  case EVENT_OBJECT_FOCUS:          kind = "window.focused"; break;
  case EVENT_SYSTEM_FOREGROUND:     kind = "window.foreground_changed"; break;
  default: return;
  }
  auto* observer = active_observer.load(std::memory_order_acquire);
  if (observer)
    observer->record_event(kind);
}

bool make_stream_id(std::string& output)
{
  unsigned char bytes[16] = {};
  if (BCryptGenRandom(nullptr, bytes, sizeof(bytes),
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return false;
  char token[33] = {};
  for (std::size_t i = 0; i < sizeof(bytes); ++i)
    std::snprintf(token + (i * 2), 3, "%02x", static_cast<unsigned>(bytes[i]));
  output.assign(token, 32);
  return true;
}
#endif
} // namespace

ObserverService::~ObserverService() { stop(); }

bool ObserverService::start()
{
#ifdef _WIN32
  if (worker_.joinable())
    return false;
  std::string generation;
  if (!make_stream_id(generation))
    return false;
  ObserverService* expected = nullptr;
  if (!active_observer.compare_exchange_strong(expected, this))
    return false; // a second active native hook owner is forbidden
  HANDLE stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!stop_event) {
    active_observer.store(nullptr);
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_handle_ = stop_event;
    ready_ = false;
    running_ = false;
    stream_ = std::move(generation);
    first_sequence_ = 1;
    next_sequence_ = 1;
    events_.clear();
  }
  try {
    worker_ = std::thread(&ObserverService::pump, this);
  } catch (...) {
    CloseHandle(stop_event);
    stop_handle_ = nullptr;
    active_observer.store(nullptr);
    return false;
  }
  std::unique_lock<std::mutex> lock(mu_);
  const bool finished_start = ready_cv_.wait_for(
      lock, std::chrono::seconds(5), [this] { return ready_; });
  const bool ok = finished_start && running_;
  lock.unlock();
  if (!ok)
    stop();
  return ok;
#else
  return false;
#endif
}

void ObserverService::stop()
{
#ifdef _WIN32
  HANDLE stop_event = nullptr;
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_event = static_cast<HANDLE>(stop_handle_);
  }
  if (stop_event)
    SetEvent(stop_event);
  if (worker_.joinable())
    worker_.join();
  {
    std::lock_guard<std::mutex> lock(mu_);
    running_ = false;
    ready_ = false;
    events_.clear();
    stream_.clear();
    first_sequence_ = next_sequence_ = 1;
    stop_handle_ = nullptr;
  }
  if (stop_event)
    CloseHandle(stop_event);
  ObserverService* expected = this;
  active_observer.compare_exchange_strong(expected, nullptr);
#else
  // Linux core-test fixtures can start a deterministic fake generation, even
  // though the production native hook provider is Windows/Wine only.
  std::lock_guard<std::mutex> lock(mu_);
  running_ = false;
  ready_ = false;
  events_.clear();
  stream_.clear();
  first_sequence_ = next_sequence_ = 1;
#endif
}

void ObserverService::pump()
{
#ifdef _WIN32
  MSG msg = {};
  // A queue belongs to this hook thread, never to a request worker.
  PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  auto* hook_objects = SetWinEventHook(
      EVENT_OBJECT_CREATE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, on_win_event, 0, 0,
      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  auto* hook_foreground = SetWinEventHook(
      EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, on_win_event, 0, 0,
      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  {
    std::lock_guard<std::mutex> lock(mu_);
    running_ = hook_objects != nullptr && hook_foreground != nullptr;
    ready_ = true;
  }
  ready_cv_.notify_all();
  if (hook_objects && hook_foreground) {
    const HANDLE stop_event = static_cast<HANDLE>(stop_handle_);
    while (true) {
      DWORD result = MsgWaitForMultipleObjects(1, &stop_event, FALSE, INFINITE, QS_ALLINPUT);
      if (result != WAIT_OBJECT_0 + 1)
        break;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT)
          goto finished;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    }
  }
finished:
  // Unhook on the same message-pump thread before relinquishing callback owner.
  if (hook_foreground)
    UnhookWinEvent(hook_foreground);
  if (hook_objects)
    UnhookWinEvent(hook_objects);
  {
    std::lock_guard<std::mutex> lock(mu_);
    running_ = false;
  }
  ObserverService* expected = this;
  active_observer.compare_exchange_strong(expected, nullptr);
#endif
}

bool ObserverService::running() const
{
  std::lock_guard<std::mutex> lock(mu_);
  return running_;
}

std::string ObserverService::stream() const
{
  std::lock_guard<std::mutex> lock(mu_);
  return running_ ? stream_ : std::string{};
}

std::uint64_t ObserverService::latest_sequence() const
{
  std::lock_guard<std::mutex> lock(mu_);
  return next_sequence_ - 1;
}

ObserverOpenCursor ObserverService::open_cursor() const
{
  std::lock_guard<std::mutex> lock(mu_);
  if (!running_)
    return {};
  return {stream_, next_sequence_ - 1};
}

#ifdef WININSPECT_TEST_HOOKS
void ObserverService::begin_synthetic(const std::string& trusted_generation)
{
  std::lock_guard<std::mutex> lock(mu_);
  if (trusted_generation.empty() || trusted_generation.size() > 96 || worker_.joinable())
    return;
  stream_ = trusted_generation;
  first_sequence_ = next_sequence_ = 1;
  events_.clear();
  ready_ = true;
  running_ = true;
}
#endif

void ObserverService::record_event(const char* canonical_kind)
{
  std::lock_guard<std::mutex> lock(mu_);
  if (!running_ || !canonical_kind)
    return;
  if (next_sequence_ > 9007199254740991ULL) {
    // JSON numbers cannot precisely encode larger counters. Fail closed.
    running_ = false;
    return;
  }
  if (events_.size() == capacity_) {
    events_.pop_front();
    ++first_sequence_;
  }
  events_.push_back(ObserverFrame{next_sequence_++, canonical_kind});
}

ObserverPoll ObserverService::poll(const std::string& expected_stream,
                                   std::uint64_t after, std::size_t max_events) const
{
  std::lock_guard<std::mutex> lock(mu_);
  ObserverPoll result;
  result.next_sequence = next_sequence_ - 1;
  if (!running_) {
    result.status = "unsupported";
    return result;
  }
  if (expected_stream.empty() || expected_stream != stream_) {
    result.status = "stale_source";
    return result;
  }
  if (max_events < 1 || max_events > capacity_ || after >= next_sequence_) {
    result.status = "invalid_cursor";
    return result;
  }
  if (after < first_sequence_ - 1) {
    result.status = "overflow";
    return result;
  }
  for (const auto& frame : events_) {
    if (frame.sequence <= after)
      continue;
    result.events.push_back(frame);
    if (result.events.size() == max_events)
      break;
  }
  if (!result.events.empty())
    result.next_sequence = result.events.back().sequence;
  else
    result.next_sequence = after;
  result.status = result.events.empty() ? "idle" : "observed";
  return result;
}

} // namespace wininspect
