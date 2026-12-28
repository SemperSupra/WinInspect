#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <cstdint>
#include <limits>
#include <memory>
#include <string>

namespace wininspect
{
  // Scoped wire references are optional and do not change the retained LRU keys.
  // The random epoch identifies the daemon lifetime, not an authority principal.
  inline bool valid_snapshot_epoch(const std::string& epoch)
  {
    if (epoch.size() != 36 || epoch == "00000000-0000-4000-8000-000000000000" ||
        epoch[14] != '4' || std::string("89ab").find(epoch[19]) == std::string::npos)
      return false;
    for (std::size_t i = 0; i < epoch.size(); ++i) {
      const auto c = epoch[i];
      if (i == 8 || i == 13 || i == 18 || i == 23) {
        if (c != '-') return false;
      } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
        return false;
      }
    }
    return true;
  }

  inline std::string scoped_snapshot_reference(const std::string& epoch, const std::string& sid)
  {
    if (!valid_snapshot_epoch(epoch) || sid.empty()) return {};
    return "scope:" + epoch + ":" + sid;
  }

  // Empty means invalid/stale reference. Legacy string IDs remain compatible.
  // Never strip a foreign epoch or fall back to the same numeric snapshot ID.
  inline std::string resolve_snapshot_reference(const std::string& ref, const std::string& epoch)
  {
    if (ref.compare(0, 6, "scope:") != 0) return ref;
    if (!valid_snapshot_epoch(epoch)) return {};
    const auto prefix = "scope:" + epoch + ":";
    if (ref.compare(0, prefix.size(), prefix) != 0) return {};
    const auto sid = ref.substr(prefix.size());
    if (sid.compare(0, 2, "s-") != 0) return {};
    return sid;
  }

  // All calls require the caller to own the state snapshot mutex.
  // IDs are canonical, contiguous and never reused within a daemon lifetime.
  inline bool snapshot_id_was_issued(const std::string& id, std::uint64_t next)
  {
    if (id.size() < 3 || id.size() > 22 || id[0] != 's' || id[1] != '-' ||
        id[2] < '1' || id[2] > '9')
      return false;
    std::uint64_t n = 0;
    for (std::size_t i = 2; i < id.size(); ++i) {
      if (id[i] < '0' || id[i] > '9')
        return false;
      const auto digit = static_cast<std::uint64_t>(id[i] - '0');
      if (n > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10)
        return false;
      n = n * 10 + digit;
    }
    return n < next;
  }

  // One admission operation for capture, subscribe and poll. If full,
  // select the oldest unpinned entry without rotating pinned entries.
  // Empty result means no admission; existing state and next ID are unchanged.
  template <typename State, typename Snapshot>
  std::string retain_snapshot_locked(State& state, std::shared_ptr<Snapshot> snapshot)
  {
    if (!snapshot || state.max_snapshots == 0 ||
        state.snaps.size() > state.max_snapshots ||
        state.snaps.size() != state.lru_order.size() ||
        state.snap_counter == 0 ||
        state.snap_counter == (std::numeric_limits<std::uint64_t>::max)())
      return {};

    auto victim = state.lru_order.end();
    if (state.snaps.size() == state.max_snapshots) {
      for (auto it = state.lru_order.begin(); it != state.lru_order.end(); ++it) {
        const auto pin = state.pinned_counts.find(*it);
        if (pin == state.pinned_counts.end() || pin->second == 0) {
          victim = it;
          break;
        }
      }
      if (victim == state.lru_order.end())
        return {};
    }

    std::string sid = "s-" + std::to_string(state.snap_counter);
    const auto inserted = state.snaps.emplace(sid, std::move(snapshot));
    if (!inserted.second)
      return {};
    try {
      state.lru_order.push_back(sid);
    }
    catch (...) {
      state.snaps.erase(inserted.first);
      throw;
    }
    if (victim != state.lru_order.end()) {
      state.snaps.erase(*victim);
      state.pinned_counts.erase(*victim);
      state.lru_order.erase(victim);
    }
    ++state.snap_counter;
    return sid;
  }
} // namespace wininspect
