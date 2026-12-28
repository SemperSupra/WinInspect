#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// One owned capture worker. A timeout abandons a result, not a driver call.
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

namespace wininspect {
  enum class CaptureWait { Completed, Busy, TimedOut, Unavailable };
  template<class Result>
  class CaptureWorker {
    static_assert(std::is_nothrow_move_assignable<Result>::value, "capture result must move without throwing");
    static_assert(std::is_nothrow_default_constructible<Result>::value, "capture result must default without throwing");
  public:
    struct Receipt { CaptureWait status; Result result{}; };
    CaptureWorker() = default;
    CaptureWorker(const CaptureWorker&) = delete;
    CaptureWorker& operator=(const CaptureWorker&) = delete;
    // Caller lifetime must be quiesced first. Do not detach or terminate a
    // thread inside a graphics provider. A hung provider can still block
    // destruction; hard shutdown requires isolated process supervision.
    ~CaptureWorker() {
      {
        std::lock_guard<std::mutex> lock(mu_);
        stopping_ = true;
        changed_.notify_all();
      }
      if (worker_.joinable()) worker_.join();
    }
    Receipt run(std::function<Result()> operation, std::chrono::milliseconds timeout) {
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      std::unique_lock<std::mutex> lock(mu_, std::try_to_lock);
      if (!lock.owns_lock()) return {CaptureWait::Busy, {}};
      if (stopping_ || !operation || timeout.count() <= 0) return {CaptureWait::Unavailable, {}};
      if (state_ != State::Idle) return {CaptureWait::Busy, {}};
      if (!worker_.joinable()) {
        try { worker_ = std::thread([this] { work(); }); }
        catch (...) { return {CaptureWait::Unavailable, {}}; }
      }
      task_ = std::move(operation);
      state_ = State::Queued;
      changed_.notify_all();
      const bool ready = changed_.wait_until(lock, deadline, [&] { return state_ == State::Ready; });
      if (!ready || std::chrono::steady_clock::now() >= deadline) {
        if (state_ == State::Queued) { task_ = {}; state_ = State::Idle; }
        else if (state_ == State::Ready) { result_ = {}; state_ = State::Idle; }
        else state_ = State::Abandoned;
        return {CaptureWait::TimedOut, {}};
      }
      Receipt receipt{CaptureWait::Completed, std::move(result_)};
      result_ = {};
      state_ = State::Idle;
      return receipt;
    }
  private:
    enum class State { Idle, Queued, Running, Ready, Abandoned };
    void work() {
      std::unique_lock<std::mutex> lock(mu_);
      for (;;) {
        changed_.wait(lock, [&] { return stopping_ || state_ == State::Queued; });
        if (stopping_) return;
        auto task = std::move(task_);
        state_ = State::Running;
        lock.unlock();
        Result result{};
        try { result = task(); } catch (...) { /* failed capture, never publish a partial result */ }
        lock.lock();
        if (state_ == State::Abandoned) state_ = State::Idle;
        else { result_ = std::move(result); state_ = State::Ready; }
        changed_.notify_all();
      }
    }
    std::mutex mu_;
    std::condition_variable changed_;
    State state_ = State::Idle;
    bool stopping_ = false;
    std::function<Result()> task_;
    Result result_{};
    std::thread worker_;
  };
}
