#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Native per-operation UIA target-revalidation primitive. No RPC change,
// selector DSL, scheduler, lease, cached UIA reference, or COM dependency.

#include <cstdint>

namespace wininspect::uia {

  struct TargetStamp
  {
    std::uintptr_t hwnd = 0;
    std::uint32_t process_id = 0;
    std::uint32_t thread_id = 0;
    std::uint32_t session_id = 0;
    std::uint64_t process_creation_ticks = 0;
  };

  // This checks a target only across one native operation. It does not prove
  // caller-side inspect -> invoke freshness; those are separate transactions.
  [[nodiscard]] constexpr bool same_live_target(const TargetStamp& before,
                                                 const TargetStamp& after) noexcept
  {
    return before.hwnd != 0 && before.process_id != 0 &&
           before.thread_id != 0 && before.process_creation_ticks != 0 &&
           before.hwnd == after.hwnd &&
           before.process_id == after.process_id &&
           before.thread_id == after.thread_id &&
           before.session_id == after.session_id &&
           before.process_creation_ticks == after.process_creation_ticks;
  }

} // namespace wininspect::uia
