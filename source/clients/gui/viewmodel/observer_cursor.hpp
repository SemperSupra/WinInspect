#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Pure read-only cursor transition; never confers target or action authority.
#include <cstdint>
#include <string>
#include <vector>

namespace wininspect_gui {
  constexpr std::uint64_t max_observer_sequence = 9007199254740991ULL;
  constexpr std::size_t observer_batch_limit = 32;

  struct ObserverCursor {
    std::string stream;
    std::uint64_t after = 0;
  };
  struct ObservedEvent {
    std::string stream;
    std::uint64_t sequence = 0;
    std::string kind;
  };

  inline bool valid_observer_cursor(const ObserverCursor& cursor)
  {
    return !cursor.stream.empty() && cursor.stream.size() <= 96 &&
           cursor.after <= max_observer_sequence;
  }

  inline bool known_observer_kind(const std::string& kind)
  {
    return kind == "window.created" || kind == "window.shown" ||
           kind == "window.hidden" || kind == "window.destroyed" ||
           kind == "window.location_changed" || kind == "window.focused" ||
           kind == "window.foreground_changed";
  }

  // Validate every row before publishing anything or advancing the offset.
  // Failed/partial batches require explicit reinspection, not silent reopen.
  inline bool advance_observer_cursor(const ObserverCursor& prior,
                                      const std::string& status,
                                      bool reinspect_required,
                                      std::uint64_t next,
                                      const std::vector<ObservedEvent>& events,
                                      ObserverCursor& accepted)
  {
    if (!valid_observer_cursor(prior) || reinspect_required ||
        next > max_observer_sequence || events.size() > observer_batch_limit)
      return false;
    if (status == "idle") {
      if (!events.empty() || next != prior.after) return false;
    } else if (status == "observed") {
      if (events.empty() || next <= prior.after) return false;
      std::uint64_t sequence = prior.after;
      for (const auto& event : events) {
        if (sequence >= max_observer_sequence || event.sequence != ++sequence ||
            event.stream != prior.stream || !known_observer_kind(event.kind))
          return false;
      }
      if (sequence != next) return false;
    } else {
      return false;
    }
    accepted = {prior.stream, next};
    return true;
  }
}
