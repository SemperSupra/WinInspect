#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Only selected, typed daemon diagnostic fields enter the GUI.
#include "wininspect/tinyjson.hpp"
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace wininspect_gui {
  using DiagnosticRows = std::vector<std::pair<std::string, std::string>>;

  inline DiagnosticRows parse_daemon_diagnostics(const std::string& raw)
  {
    using namespace wininspect::json;
    const auto response = parse(raw);
    if (!response.is_obj()) throw std::runtime_error("Invalid diagnostic response");
    const auto& envelope = response.as_obj();
    const auto id = envelope.find("id"), ok = envelope.find("ok"), result = envelope.find("result");
    if (id == envelope.end() || !id->second.is_str() || id->second.as_str() != "gui-diag" ||
        ok == envelope.end() || !ok->second.is_bool() || !ok->second.as_bool() ||
        result == envelope.end() || !result->second.is_obj())
      throw std::runtime_error("Diagnostic observation unavailable");
    const auto& bundle = result->second.as_obj();
    DiagnosticRows rows;
    auto text = [&](const Object& obj, const char* key, const char* label) {
      const auto it = obj.find(key);
      if (it == obj.end() || !it->second.is_str() || it->second.as_str().empty() ||
          it->second.as_str().size() > 256)
        throw std::runtime_error("Invalid diagnostic text");
      rows.emplace_back(label, it->second.as_str());
    };
    auto object = [](const Object& obj, const char* key) -> const Object& {
      const auto it = obj.find(key);
      if (it == obj.end() || !it->second.is_obj())
        throw std::runtime_error("Invalid diagnostic object");
      return it->second.as_obj();
    };
    auto count = [&](const Object& obj, const char* key, const char* label) {
      const auto it = obj.find(key);
      if (it == obj.end() || !it->second.is_num()) throw std::runtime_error("Missing diagnostic count");
      const auto n = it->second.as_num();
      // JSON numbers cannot preserve every uint64_t; reject imprecise values.
      if (!std::isfinite(n) || n < 0 || n > 9007199254740991.0 || std::floor(n) != n)
        throw std::runtime_error("Invalid diagnostic count");
      rows.emplace_back(label, std::to_string(static_cast<unsigned long long>(n)));
    };
    text(bundle, "version", "Daemon version");
    text(bundle, "protocol", "Daemon wire version");
    const auto& caps = object(bundle, "capabilities");
    text(caps, "os", "Daemon OS");
    text(caps, "arch", "Daemon architecture");
    const auto& features = object(caps, "features");
    for (const auto* key : {"uia", "clipboard", "input_injection", "dxgi_capture"}) {
      const auto it = features.find(key);
      if (it == features.end() || !it->second.is_bool())
        throw std::runtime_error("Invalid diagnostic capability");
      rows.emplace_back(std::string("Reported capability: ") + key, it->second.as_bool() ? "Available" : "Unavailable");
    }
    const auto& metrics = object(bundle, "metrics");
    count(metrics, "total_calls", "Reported RPC calls (engine scope)");
    count(metrics, "total_methods", "Reported RPC methods (engine scope)");
    // Never display raw health, identity, paths, request arguments or arbitrary keys.
    return rows;
  }
}
