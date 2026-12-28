#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Single acceptor owns a fixed number of workers. No unbounded queue or detach.
#include <array>
#include <atomic>
#include <cstddef>
#include <thread>
#include <utility>

namespace wininspectd {
  template<std::size_t Limit>
  class WebWorkers {
    static_assert(Limit > 0, "positive worker limit required");
    struct Slot {
      std::atomic<bool> done{true};
      std::thread worker;
    };
  public:
    WebWorkers() = default;
    WebWorkers(const WebWorkers&) = delete;
    WebWorkers& operator=(const WebWorkers&) = delete;
    ~WebWorkers() { stop_and_join(); }

    // These methods are called by the sole acceptor, never by workers.
    // False means ownership of the offered resource stays with the caller.
    template<class Task>
    bool try_start(Task&& task) {
      if (stopping_) return false;
      reap();
      for (auto& slot : slots_) {
        if (slot.worker.joinable()) continue;
        slot.done.store(false, std::memory_order_relaxed);
        try {
          slot.worker = std::thread([&slot, work = std::forward<Task>(task)]() mutable {
            try { work(); } catch (...) { /* owned connection unwinds */ }
            slot.done.store(true, std::memory_order_release);
          });
        } catch (...) {
          slot.done.store(true, std::memory_order_relaxed);
          return false;
        }
        return true;
      }
      return false;
    }
    void reap() {
      for (auto& slot : slots_)
        if (slot.worker.joinable() && slot.done.load(std::memory_order_acquire))
          slot.worker.join();
    }
    void stop_and_join() {
      stopping_ = true;
      for (auto& slot : slots_)
        if (slot.worker.joinable()) slot.worker.join();
    }
  private:
    std::array<Slot, Limit> slots_{};
    bool stopping_ = false;
  };
}
