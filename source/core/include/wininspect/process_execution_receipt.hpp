#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
#include "process_execution.hpp"
#include "tinyjson.hpp"
#include "base64.hpp"

namespace wininspect {
  inline bool process_output_is_utf8(const std::string& bytes)
  {
    // Reuse the strict wire parser rather than invent a second UTF-8 decoder.
    try { (void)json::parse(json::dumps(json::Value(bytes))); return true; }
    catch (const json::ParseError&) { return false; }
  }

  inline json::Object process_execution_receipt(const ProcessExecResult& result)
  {
    const bool stdout_text = process_output_is_utf8(result.stdout_str);
    const bool stderr_text = process_output_is_utf8(result.stderr_str);
    json::Object out;
    out["pid"] = static_cast<double>(result.pid);
    // Preserve valid legacy text. A partial UTF-8 scalar or binary child output
    // must not corrupt the JSON envelope: exact captured bytes are always base64.
    out["stdout"] = stdout_text ? result.stdout_str : std::string{};
    out["stderr"] = stderr_text ? result.stderr_str : std::string{};
    out["stdout_text_valid"] = stdout_text;
    out["stderr_text_valid"] = stderr_text;
    out["stdout_base64"] = base64::encode(std::vector<uint8_t>(result.stdout_str.begin(), result.stdout_str.end()));
    out["stderr_base64"] = base64::encode(std::vector<uint8_t>(result.stderr_str.begin(), result.stderr_str.end()));
    out["stdout_bytes"] = static_cast<double>(result.stdout_str.size());
    out["stderr_bytes"] = static_cast<double>(result.stderr_str.size());
    out["stdout_limit_bytes"] = static_cast<double>(process_stream_limit);
    out["stderr_limit_bytes"] = static_cast<double>(process_stream_limit);
    out["exit_code"] = static_cast<double>(result.exit_code);
    out["status"] = std::string(process_exec_status(result.status));
    out["started"] = result.started;
    out["completed"] = result.completed;
    out["timed_out"] = result.timed_out;
    out["output_complete"] = result.output_complete;
    out["stdout_truncated"] = result.stdout_truncated;
    out["stderr_truncated"] = result.stderr_truncated;
    out["cleanup_verified"] = result.cleanup_verified;
    out["exit_code_observed"] = result.exit_code_observed;
    out["native_error"] = static_cast<double>(result.native_error);
    out["failure_stage"] = result.failure_stage;
    return out;
  }

  inline const char* process_execution_error_code(const ProcessExecResult& result)
  {
    if (!result.cleanup_verified) return "E_PROCESS_CLEANUP_UNVERIFIED";
    switch (result.status) {
    case ProcessExecStatus::LaunchFailed: return "E_PROCESS_LAUNCH_FAILED";
    case ProcessExecStatus::TimedOut: return "E_PROCESS_TIMEOUT";
    case ProcessExecStatus::OutputLimit: return "E_PROCESS_OUTPUT_LIMIT";
    default: return "E_PROCESS_OBSERVATION_FAILED";
    }
  }
}
