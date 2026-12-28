#pragma once
#include "response_outcome.hpp"

namespace wininspect_cli {
struct LifecycleReceipt {
  std::string code;
  std::string message;
  // A shutdown acknowledgement never proves process exit. No automatic
  // follow-on launch is permitted without a separate process-exit oracle.
  bool may_start_replacement = false;
};

inline LifecycleReceipt shutdown_receipt(const std::string& raw, const std::string& id) {
  const auto outcome = classify_response(raw, id);
  if (outcome == ResponseOutcome::Invalid)
    return {"E_OUTCOME_UNKNOWN", "Shutdown outcome unknown; observe the original daemon before another lifecycle request", false};
  const auto object = wininspect::json::parse(raw).as_obj();
  if (outcome == ResponseOutcome::Success) {
    const auto result = object.find("result");
    if (result == object.end() || !result->second.is_obj())
      return {"E_OUTCOME_UNKNOWN", "Shutdown acknowledgement is missing; observe before another lifecycle request", false};
    const auto& detail = result->second.as_obj();
    const auto accepted = detail.find("accepted");
    if (accepted == detail.end() || !accepted->second.is_bool() || !accepted->second.as_bool())
      return {"E_OUTCOME_UNKNOWN", "Shutdown acceptance is unverified; observe before another lifecycle request", false};
    return {"E_POSTCONDITION_UNVERIFIED", "Shutdown request acknowledged; stopped state is unverified. No replacement daemon was launched", false};
  }
  auto error = object.find("error");
  LifecycleReceipt result{"E_DAEMON_REJECTED", "Daemon refused the shutdown request", false};
  if (error != object.end() && error->second.is_obj()) {
    const auto& detail = error->second.as_obj();
    const auto code = detail.find("code"), message = detail.find("message");
    if (code != detail.end() && code->second.is_str()) result.code = code->second.as_str();
    if (message != detail.end() && message->second.is_str()) result.message = message->second.as_str();
  }
  return result;
}
} // namespace wininspect_cli
