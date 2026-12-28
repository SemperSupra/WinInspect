#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Transport-neutral one-shot capture child supervision. Adapter owns process,
// output pipe and containment group; all read/poll operations must be nonblocking.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace wininspect {
  using ChildClock = std::chrono::steady_clock;
  enum class ChildRead { Data, Idle, End, Error };
  struct ChildChunk { ChildRead status; std::size_t size; };
  enum class ChildExit { Running, Clean, Failed, Unverified };
  enum class ChildOutcome { Complete, Invalid, Failed, TimedOut, ContainmentUnverified };
  struct ChildReceipt { ChildOutcome outcome; std::string payload; };
  inline constexpr std::size_t capture_child_max_encoded = 9 * 1024 * 1024;

  // One dedicated pipe carries exactly WIC1 followed by the expected number
  // of base64 bytes, then EOF. Size comes from the parent's checked layout,
  // never from the child. Publish only after clean, contained process exit.
  // On any failure the adapter must stop and verify/reap its entire group.
  // Unverified cleanup is a terminal fault; caller must fence new launches.
  template<class Child, class Validate>
  ChildReceipt collect_capture_child(Child& child, std::size_t expected,
                                     ChildClock::time_point deadline,
                                     std::chrono::milliseconds cleanup_budget,
                                     Validate validate)
  {
    auto failure = [&](ChildOutcome outcome) {
      bool reaped = false;
      try { reaped = child.stop_and_reap(ChildClock::now() + cleanup_budget); }
      catch (...) {}
      return ChildReceipt{reaped ? outcome : ChildOutcome::ContainmentUnverified, {}};
    };
    if (!expected || expected > capture_child_max_encoded || cleanup_budget.count() <= 0)
      return failure(ChildOutcome::Invalid);
    try {
      const auto total = expected + 4;
      std::string bytes;
      bytes.reserve(total);
      bool eof = false;
      while (ChildClock::now() < deadline) {
        bool progress = false;
        if (!eof) {
          char buffer[8192];
          // One extra byte detects trailing content without growing storage.
          const auto limit = (std::min)(sizeof(buffer), total - bytes.size() + 1);
          const auto chunk = child.read(buffer, limit);
          if (chunk.status == ChildRead::Data) {
            if (!chunk.size || chunk.size > limit || chunk.size > total - bytes.size())
              return failure(ChildOutcome::Invalid);
            bytes.append(buffer, chunk.size);
            progress = true;
            const auto prefix = (std::min)(bytes.size(), std::size_t{4});
            if (bytes.compare(0, prefix, "WIC1", prefix) != 0)
              return failure(ChildOutcome::Invalid);
          } else if (chunk.status == ChildRead::End) eof = true;
          else if (chunk.status == ChildRead::Error) return failure(ChildOutcome::Failed);
        }
        const auto state = child.poll();
        if (state == ChildExit::Failed || state == ChildExit::Unverified)
          return failure(ChildOutcome::Failed);
        if (state == ChildExit::Clean && eof) {
          if (bytes.size() != total || !validate(std::string_view(bytes).substr(4)))
            return failure(ChildOutcome::Invalid);
          if (ChildClock::now() >= deadline) return failure(ChildOutcome::TimedOut);
          bytes.erase(0, 4);
          return {ChildOutcome::Complete, std::move(bytes)};
        }
        // Cooperative wait, never resets the operation deadline.
        if (!progress)
          std::this_thread::sleep_until((std::min)(deadline, ChildClock::now() + std::chrono::milliseconds(2)));
      }
      return failure(ChildOutcome::TimedOut);
    } catch (...) { return failure(ChildOutcome::Failed); }
  }
}
