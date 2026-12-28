#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
#include "viewmodel.hpp"
#include <cstddef>
#include <utility>

namespace wininspect_gui {
  struct SearchBudget {
    std::size_t remaining = 10000;
    bool partial = false;
  };

  // Retain only matching nodes and their ancestors, never copy a whole
  // unfiltered subtree on a match. The caller separately caps native rows.
  template <typename Match>
  bool bounded_filter(const Node& input, Node& result, SearchBudget& budget,
                      const Match& match, unsigned depth = 0)
  {
    if (budget.remaining == 0 || depth > 128) {
      budget.partial = true;
      return false;
    }
    --budget.remaining;
    result = {input.hwnd, input.label, {}};
    const bool self = match(input);
    for (const auto& child : input.children) {
      if (budget.remaining == 0) { budget.partial = true; break; }
      Node retained;
      if (bounded_filter(child, retained, budget, match, depth + 1))
        result.children.push_back(std::move(retained));
    }
    return self || !result.children.empty();
  }
}
