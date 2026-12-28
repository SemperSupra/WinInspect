// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "viewmodel.hpp"
#include "wininspect/tinyjson.hpp"
#include <set>
#include <stdexcept>
#include <utility>

using wininspect::json::Array;
using wininspect::json::Object;
using wininspect::json::Value;

namespace wininspect_gui {

  static Value observe(ITransport& transport, const char* id, const char* method, Object params)
  {
    params["canonical"] = true;
    Object req;
    req["id"] = std::string(id);
    req["method"] = std::string(method);
    req["params"] = std::move(params);
    const auto raw = transport.request(wininspect::json::dumps(req));
    Value parsed;
    try { parsed = wininspect::json::parse(raw); }
    catch (...) { throw ObservationError(ObservationFailure::InvalidResponse); }
    if (!parsed.is_obj())
      throw ObservationError(ObservationFailure::InvalidResponse);
    const auto& obj = parsed.as_obj();
    const auto received = obj.find("id");
    const auto ok = obj.find("ok");
    const auto result = obj.find("result");
    if (received == obj.end() || !received->second.is_str() || received->second.as_str() != id ||
        ok == obj.end() || !ok->second.is_bool())
      throw ObservationError(ObservationFailure::InvalidResponse);
    if (!ok->second.as_bool()) {
      const auto error = obj.find("error");
      if (error == obj.end() || !error->second.is_obj())
        throw ObservationError(ObservationFailure::InvalidResponse);
      const auto& detail = error->second.as_obj();
      const auto code = detail.find("code"), message = detail.find("message");
      if (code == detail.end() || !code->second.is_str() || code->second.as_str().empty() ||
          message == detail.end() || !message->second.is_str())
        throw ObservationError(ObservationFailure::InvalidResponse);
      throw ObservationError(reported_observation_failure(code->second.as_str()));
    }
    if (result == obj.end())
      throw ObservationError(ObservationFailure::InvalidResponse);
    return result->second;
  }

  static std::string string_field(const Object& obj, const char* key)
  {
    const auto it = obj.find(key);
    return it != obj.end() && it->second.is_str() ? it->second.as_str() : "";
  }

  static Node parse_node(const Value& value, std::set<std::string>& seen, unsigned depth)
  {
    if (!value.is_obj() || depth > 128 || seen.size() >= 100000)
      throw ObservationError(ObservationFailure::InvalidResponse);
    const auto& obj = value.as_obj();
    Node n;
    n.hwnd = string_field(obj, "hwnd");
    if (n.hwnd.empty() || !seen.insert(n.hwnd).second)
      throw ObservationError(ObservationFailure::InvalidResponse);
    const auto title = string_field(obj, "title");
    const auto klass = string_field(obj, "class_name");
    n.label = !title.empty() ? title : (!klass.empty() ? klass : n.hwnd);
    if (!title.empty() && !klass.empty())
      n.label += " [" + klass + "]";
    const auto children = obj.find("children");
    if (children != obj.end()) {
      if (!children->second.is_arr())
        throw ObservationError(ObservationFailure::InvalidResponse);
      for (const auto& child : children->second.as_arr())
        n.children.push_back(parse_node(child, seen, depth + 1));
    }
    return n;
  }

  ViewModel::ViewModel(ITransport* t) : t_(t) {}

  void ViewModel::refresh()
  {
    // A failed refresh keeps previous observations but invalidates selection.
    snapshot_id_.clear();
    observed_handles_.clear();
    props_.clear();
    const auto capture = observe(*t_, "gui-1", "snapshot.capture", {{"scoped", true}});
    if (!capture.is_obj())
      throw ObservationError(ObservationFailure::InvalidResponse);
    auto sid = string_field(capture.as_obj(), "snapshot_id");
    // An older daemon may ignore the opt-in. Refuse its unscoped reference
    // rather than silently binding to a reused numeric ID after restart.
    if (sid.size() <= 45 || sid.compare(0, 6, "scope:") != 0 ||
        sid.compare(42, 3, ":s-") != 0)
      throw ObservationError(ObservationFailure::IncompatibleDaemon);

    Object params;
    params["snapshot_id"] = sid;
    const auto result = observe(*t_, "gui-2", "window.getTree", std::move(params));
    if (!result.is_arr())
      throw ObservationError(ObservationFailure::InvalidResponse);
    std::vector<Node> next;
    std::set<std::string> handles;
    for (const auto& value : result.as_arr())
      next.push_back(parse_node(value, handles, 0));
    tree_.swap(next);
    observed_handles_.swap(handles);
    snapshot_id_ = std::move(sid);
  }

  void ViewModel::select_hwnd(const std::string& hwnd)
  {
    props_.clear();
    if (snapshot_id_.empty() || observed_handles_.count(hwnd) != 1)
      throw ObservationError(ObservationFailure::SnapshotExpired);
    Object params;
    params["snapshot_id"] = snapshot_id_;
    params["hwnd"] = hwnd;
    const auto result = observe(*t_, "gui-4", "window.getInfo", std::move(params));
    if (!result.is_obj() || string_field(result.as_obj(), "hwnd") != hwnd)
      throw ObservationError(ObservationFailure::InvalidResponse);
    std::vector<Property> next;
    for (const auto& [key, value] : result.as_obj())
      next.push_back({key, value.is_str() ? value.as_str() : wininspect::json::dumps(value)});
    props_.swap(next);
  }

} // namespace wininspect_gui
