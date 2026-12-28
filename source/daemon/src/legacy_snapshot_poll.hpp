#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
#include <cstdint>
#include <utility>

namespace wininspectd {
  inline constexpr unsigned legacy_ws_max_polls = 32;
  // One connection owns one previous snapshot. Never advance on refusal,
  // failed delivery or a partial batch; a failed stream cannot resume.
  template<class Snapshot>
  class LegacySnapshotPoll {
  public:
    explicit LegacySnapshotPoll(Snapshot initial) : previous_(std::move(initial)) {}
    template<class Capture, class Diff, class Send>
    bool poll(Capture capture, Diff diff, Send send) {
      if (terminal_ || delivered_ >= legacy_ws_max_polls) {
        terminal_ = true; return false;
      }
      try {
        auto current = capture();
        auto payload = diff(current, previous_, delivered_ + 1);
        if (!payload || !send(*payload)) { terminal_ = true; return false; }
        previous_ = std::move(current);
        ++delivered_;
        return true;
      } catch (...) { terminal_ = true; return false; }
    }
    unsigned delivered() const { return delivered_; }
  private:
    Snapshot previous_;
    unsigned delivered_ = 0;
    bool terminal_ = false;
  };
}
