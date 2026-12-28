#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Bounded collection for the existing process.execute operation. This does not
// grant launch authority or define a general process supervisor.
#include "capture_child.hpp"
#include <cstdint>

namespace wininspect {
  enum class ProcessExecStatus { LaunchFailed, Completed, TimedOut, OutputLimit, ObservationFailed };

  inline const char* process_exec_status(ProcessExecStatus status)
  {
    switch (status) {
    case ProcessExecStatus::LaunchFailed: return "launch_failed";
    case ProcessExecStatus::Completed: return "completed";
    case ProcessExecStatus::TimedOut: return "timed_out";
    case ProcessExecStatus::OutputLimit: return "output_limit";
    case ProcessExecStatus::ObservationFailed: return "observation_failed";
    }
    return "observation_failed";
  }

  // At most 128 KiB of raw output. Even JSON's worst-case six-byte escaping
  // leaves room for a receipt within the existing 1 MiB client response budget.
  inline constexpr std::size_t process_stream_limit = 64 * 1024;
  inline constexpr auto process_operation_budget = std::chrono::seconds(30);
  inline constexpr auto process_cleanup_budget = std::chrono::seconds(1);

  struct ProcessExecResult
  {
    // Existing fields retain their names/order. -1 is never an observed exit
    // code unless exit_code_observed is true.
    uint32_t pid{};
    std::string stdout_str;
    std::string stderr_str;
    int exit_code{-1};
    ProcessExecStatus status{ProcessExecStatus::LaunchFailed};
    bool started{}; // CreateProcess returned an owned handle, even if suspended.
    bool completed{}; // Normal collection finished inside the operation budget.
    bool timed_out{};
    bool output_complete{}; // Both pipes reached EOF; never inferred from exit.
    bool stdout_truncated{};
    bool stderr_truncated{};
    bool cleanup_verified{}; // Owned process exited and owned group is empty.
    bool exit_code_observed{};
    uint32_t native_error{};
    std::string failure_stage;
  };

  inline bool process_exec_complete(const ProcessExecResult& result)
  {
    return result.status == ProcessExecStatus::Completed && result.started &&
        result.completed && result.output_complete && result.cleanup_verified &&
        result.exit_code_observed && !result.timed_out &&
        !result.stdout_truncated && !result.stderr_truncated;
  }

  // Child owns the process/group and two pipe readers. read(stderr, ...) and
  // poll() must not wait; exit_code(int&) succeeds only after observed exit.
  // stop_and_reap must act solely on owned handles and verify group retirement.
  // The native adapter must fence future admission if that cleanup is uncertain.
  template<class Child>
  ProcessExecResult collect_process_output(Child& child, ProcessExecResult result,
                                          ChildClock::time_point deadline,
                                          std::chrono::milliseconds cleanup_budget,
                                          std::size_t stream_limit = process_stream_limit)
  {
    bool eof[2] = {false, false};
    auto observe_exit = [&] {
      int code = -1;
      if (child.exit_code(code)) {
        result.exit_code = code;
        result.exit_code_observed = true;
      }
    };
    auto failure = [&](ProcessExecStatus status) {
      result.status = status;
      result.timed_out = status == ProcessExecStatus::TimedOut;
      result.output_complete = eof[0] && eof[1];
      try { result.cleanup_verified = child.stop_and_reap(ChildClock::now() + cleanup_budget); }
      catch (...) { result.cleanup_verified = false; }
      try { observe_exit(); } catch (...) {}
      return std::move(result); // captured result is not eligible for implicit move
    };
    if (!result.started || !stream_limit || stream_limit > process_stream_limit ||
        result.stdout_str.size() > stream_limit || result.stderr_str.size() > stream_limit ||
        cleanup_budget.count() <= 0)
      return failure(ProcessExecStatus::ObservationFailed);
    try {
      while (ChildClock::now() < deadline) {
        bool progress = false;
        // Fairly drain each stream once per iteration. Neither EOF can block
        // the other producer, and partial output never resets the deadline.
        for (unsigned stream = 0; stream != 2; ++stream) {
          if (eof[stream]) continue;
          auto& output = stream ? result.stderr_str : result.stdout_str;
          char buffer[8192];
          const auto room = stream_limit - output.size();
          const auto limit = (std::min)(sizeof(buffer), room + 1);
          const auto chunk = child.read(stream != 0, buffer, limit);
          if (chunk.status == ChildRead::Data) {
            if (!chunk.size || chunk.size > limit)
              return failure(ProcessExecStatus::ObservationFailed);
            output.append(buffer, (std::min)(room, chunk.size));
            progress = true;
            if (chunk.size > room) {
              (stream ? result.stderr_truncated : result.stdout_truncated) = true;
              return failure(ProcessExecStatus::OutputLimit);
            }
          } else if (chunk.status == ChildRead::End) eof[stream] = true;
          else if (chunk.status == ChildRead::Error)
            return failure(ProcessExecStatus::ObservationFailed);
        }
        const auto state = child.poll();
        if (state == ChildExit::Unverified)
          return failure(ProcessExecStatus::ObservationFailed);
        if ((state == ChildExit::Clean || state == ChildExit::Failed) && eof[0] && eof[1]) {
          observe_exit();
          if (!result.exit_code_observed)
            return failure(ProcessExecStatus::ObservationFailed);
          if (ChildClock::now() >= deadline) return failure(ProcessExecStatus::TimedOut);
          result.status = ProcessExecStatus::Completed;
          result.completed = result.output_complete = result.cleanup_verified = true;
          return result;
        }
        if (!progress)
          std::this_thread::sleep_until((std::min)(deadline, ChildClock::now() + std::chrono::milliseconds(2)));
      }
      return failure(ProcessExecStatus::TimedOut);
    } catch (...) { return failure(ProcessExecStatus::ObservationFailed); }
  }
}
