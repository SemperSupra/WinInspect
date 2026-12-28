#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Transport-only v0.5 named-pipe first-request version stamp.
// The daemon's policy/authorization remains the sole authority.
#include <string>
#include <utility>
#include "wininspect/tinyjson.hpp"
#include "wininspect/types.hpp"

namespace wininspect_gui {

  inline bool bind_pipe_protocol_version(const std::string& request,
                                         std::string& wire)
  {
    wire.clear();
    constexpr std::size_t kMaxPipeMessage = 10 * 1024 * 1024;
    if (request.empty() || request.size() > kMaxPipeMessage)
      return false;
    try {
      auto parsed = wininspect::json::parse(request);
      if (!parsed.is_obj())
        return false;
      auto root = parsed.as_obj();
      const auto it = root.find("params");
      if (it == root.end() || !it->second.is_obj())
        return false;
      auto params = it->second.as_obj();
      const auto prior = params.find("protocol_version");
      if (prior != params.end() &&
          (!prior->second.is_str() ||
           prior->second.as_str() != std::string(wininspect::PROTOCOL_VERSION)))
        return false;
      params["protocol_version"] = std::string(wininspect::PROTOCOL_VERSION);
      root["params"] = params;
      auto encoded = wininspect::json::dumps(root);
      if (encoded.empty() || encoded.size() > kMaxPipeMessage)
        return false;
      wire = std::move(encoded);
      return true;
    }
    catch (...) {
      return false;
    }
  }

} // namespace wininspect_gui
