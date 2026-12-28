#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <cstddef>

namespace wininspect_gui {

// The visible workspace order, and F6 pane order, are stable presentation
// contracts. Hidden, unfinished workspaces never enter keyboard navigation.
inline constexpr std::size_t workspace_count = 5;
inline constexpr std::size_t focus_area_count = 4;

inline constexpr std::size_t cycle_index(std::size_t current, std::size_t count,
                                         bool reverse) noexcept {
  if (count == 0) return 0;
  if (current >= count) return reverse ? count - 1 : 0;
  return reverse ? (current == 0 ? count - 1 : current - 1)
                 : (current + 1 == count ? 0 : current + 1);
}

struct AutomaticRefreshState {
  bool enabled = false;
  bool closing = false;
  bool busy = false;
  bool searching = false;
  bool target_selected = false;
  bool observation_workspace = false;
  bool app_foreground = false;
  bool reading_observation = false;
};

inline constexpr bool may_refresh_automatically(const AutomaticRefreshState& s) noexcept {
  // Focus is not a complete screen-reader reading-state oracle. Automatic
  // refresh is therefore opt-in, and never replaces an actively focused
  // observation, search, or status pane, even when there is no selected row.
  return s.enabled && !s.closing && !s.busy && !s.searching &&
      !s.target_selected && s.observation_workspace && s.app_foreground &&
      !s.reading_observation;
}

} // namespace wininspect_gui
