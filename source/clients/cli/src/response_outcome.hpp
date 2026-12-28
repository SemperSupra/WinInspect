#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
#include "wininspect/tinyjson.hpp"
#include <string>

namespace wininspect_cli {
enum class ResponseOutcome { Success, DaemonError, Invalid };
inline ResponseOutcome classify_response(const std::string& raw, const std::string& expected_id)
{
  try {
    const auto value = wininspect::json::parse(raw);
    if (!value.is_obj())
      return ResponseOutcome::Invalid;
    const auto& obj = value.as_obj();
    const auto id = obj.find("id");
    const auto ok = obj.find("ok");
    if (id == obj.end() || !id->second.is_str() || id->second.as_str() != expected_id ||
        ok == obj.end() || !ok->second.is_bool())
      return ResponseOutcome::Invalid;
    if (ok->second.as_bool())
      return obj.find("result") != obj.end() ? ResponseOutcome::Success : ResponseOutcome::Invalid;
    const auto error = obj.find("error");
    if (error == obj.end() || !error->second.is_obj()) return ResponseOutcome::Invalid;
    const auto& detail = error->second.as_obj();
    const auto code = detail.find("code"), message = detail.find("message");
    if (code == detail.end() || !code->second.is_str() || code->second.as_str().empty() ||
        message == detail.end() || !message->second.is_str()) return ResponseOutcome::Invalid;
    return ResponseOutcome::DaemonError;
  } catch (...) {
    return ResponseOutcome::Invalid;
  }
}
} // namespace wininspect_cli
