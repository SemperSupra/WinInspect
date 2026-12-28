#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace wininspect_gui {

struct InspectionRequest {
  std::string hwnd;
  std::uint64_t generation = 0;
};

struct InspectionReadiness {
  bool busy = false;
  bool observation_current = false;
  bool searching = false;
  bool closing = false;
  bool inspect_visible = false;
};

// A single human selection, not an RPC retry queue. Busy observations retain
// only the latest requested selection. Completing unrelated work cannot invent
// an inspection, and consuming an intention never retries a failed dispatch.
class InspectionSelection {
public:
  void select(std::string hwnd) {
    ++generation_;
    hwnd_ = std::move(hwnd);
    pending_ = !hwnd_.empty();
  }

  void invalidate() noexcept {
    ++generation_;
    hwnd_.clear();
    pending_ = false;
  }

  bool selected() const noexcept { return !hwnd_.empty(); }
  bool pending() const noexcept { return pending_; }

  std::optional<InspectionRequest> take_pending(const InspectionReadiness& ready) {
    if (!pending_ || ready.busy || !ready.observation_current || ready.searching ||
        ready.closing || !ready.inspect_visible)
      return std::nullopt;
    InspectionRequest request{hwnd_, generation_};
    pending_ = false;
    return request;
  }

  bool accepts(std::uint64_t generation) const noexcept {
    return selected() && generation == generation_;
  }

private:
  std::uint64_t generation_ = 0;
  std::string hwnd_;
  bool pending_ = false;
};

inline const wchar_t* window_list_feedback(bool has_rows, bool filtered,
                                          bool partial) noexcept {
  if (partial) return L"Partial window results; refine search or refresh";
  if (!has_rows) return filtered ? L"No matching windows. Change or clear Find."
                                : L"No observed windows. Refresh to check again.";
  return filtered ? L"Select a matching window" : L"Select a window to inspect";
}

} // namespace wininspect_gui
