#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include "snapshot_retention.hpp"

namespace wininspect {
  // State must outlive every guard. Only one transition acquires a pin.
  template<class State, class Snapshot>
  class SnapshotPin {
  public:
    SnapshotPin() = default;
    SnapshotPin(State* state, const std::string& id) { reset(state, id); }
    ~SnapshotPin() { clear(); }
    SnapshotPin(const SnapshotPin&) = delete;
    SnapshotPin& operator=(const SnapshotPin&) = delete;
    SnapshotPin(SnapshotPin&& other) noexcept
      : state_(std::exchange(other.state_, nullptr)), sid_(std::move(other.sid_)) { other.sid_.clear(); }
    SnapshotPin& operator=(SnapshotPin&& other) noexcept {
      if (this != &other) {
        clear(); state_ = std::exchange(other.state_, nullptr);
        sid_ = std::move(other.sid_); other.sid_.clear();
      }
      return *this;
    }
    struct Lookup { std::shared_ptr<Snapshot> snapshot; bool evicted = false; };
    void reset(State* state, const std::string& id) {
      if (state) (void)lookup_and_pin(*state, id);
      else clear();
    }
    Lookup lookup_and_pin(State& state, const std::string& id) {
      // id may alias sid(); copy before clearing the old ownership.
      std::string owned(id);
      clear();
      std::lock_guard<std::mutex> lock(state.snapshots_mu);
      const auto found = state.snaps.find(owned);
      if (found == state.snaps.end())
        return {nullptr, snapshot_id_was_issued(owned, state.snap_counter)};
      const auto order = std::find(state.lru_order.begin(), state.lru_order.end(), owned);
      if (owned.empty() || !found->second || order == state.lru_order.end()) return {};
      auto pin = state.pinned_counts.try_emplace(owned, 0).first;
      if (pin->second < 0 || pin->second == (std::numeric_limits<int>::max)()) return {};
      ++pin->second;
      state_ = &state;
      sid_.swap(owned);
      state.lru_order.splice(state.lru_order.end(), state.lru_order, order);
      return {found->second, false};
    }
    void clear() {
      if (state_ && !sid_.empty()) {
        std::lock_guard<std::mutex> lock(state_->snapshots_mu);
        const auto pin = state_->pinned_counts.find(sid_);
        // Never allocate phantom entries or underflow on release.
        if (pin != state_->pinned_counts.end() && pin->second > 0) --pin->second;
      }
      state_ = nullptr; sid_.clear();
    }
    const std::string& sid() const { return sid_; }
  private:
    State* state_ = nullptr;
    std::string sid_;
  };
}
