#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/core.hpp"

namespace wininspect {

// Keep the existing REST envelope while preserving structured failure evidence.
// A failed operation never publishes its partial receipt as a successful result.
inline json::Object http_response_object(const CoreResponse& response)
{
  json::Object result;
  result["ok"] = response.ok;
  result["id"] = response.id;
  if (response.ok) {
    result["result"] = response.result;
  } else {
    if (!response.error_code.empty()) result["error_code"] = response.error_code;
    if (!response.error_message.empty()) result["error_message"] = response.error_message;
    if (!response.error_data.is_null()) result["error_data"] = response.error_data;
  }
  return result;
}

} // namespace wininspect
