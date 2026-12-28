// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "control_manager.hpp"
#include "wininspect/logger.hpp"
#include "wininspect/tinyjson.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>

namespace wininspectd {

  ControlManager::ControlManager() {}
  ControlManager::~ControlManager() {}

  // Reserve zero as a permanently invalid epoch if the counter exhausts.
  // Failure is preferable to wrapping and revalidating an old lease.
  static void advance_generation(std::uint64_t& generation)
  {
    if (generation == 0)
      return;
    if (generation == std::numeric_limits<std::uint64_t>::max())
      generation = 0;
    else
      ++generation;
  }

  // Format check is an additional guard at mTLS ingress. Origin is carried
  // separately and never inferred from this caller-visible string.
  static bool valid_mtls_identity_shape(const std::string& id)
  {
    constexpr std::size_t prefix = 5, digest = 64, nonce = 44;
    constexpr std::size_t separator = prefix + digest;
    if (id.size() != separator + 1 + nonce ||
        id.compare(0, prefix, "mtls:") != 0 ||
        id[separator] != ':' || id.back() != '=')
      return false;
    for (std::size_t i = prefix; i < separator; ++i) {
      const char c = id[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
        return false;
    }
    for (std::size_t i = separator + 1; i + 1 < id.size(); ++i) {
      const char c = id[i];
      if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '+' || c == '/'))
        return false;
    }
    return true;
  }

  bool ControlManager::take_control(wininspect::ControllerType who, const std::string& id)
  {
    return take_control_with_origin(who, id, ControllerOrigin::OtherTrusted);
  }

  bool ControlManager::take_control_mtls(wininspect::ControllerType who,
                                         const std::string& id)
  {
    if ((who != wininspect::ControllerType::Agent &&
         who != wininspect::ControllerType::Script) ||
        !valid_mtls_identity_shape(id))
      return false;
    return take_control_with_origin(who, id, ControllerOrigin::MutualTls);
  }

  bool ControlManager::take_control_with_origin(wininspect::ControllerType who,
                                                const std::string& id,
                                                ControllerOrigin origin)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (origin == ControllerOrigin::Unbound ||
        origin == ControllerOrigin::LocalHuman ||
        (origin == ControllerOrigin::MutualTls &&
         who == wininspect::ControllerType::Human))
      return false;
    // Epoch exhaustion must deny automated re-admission, but never block
    // a trusted local human from taking control of the desktop.
    if (authority_generation_ == 0 && who != wininspect::ControllerType::Human)
      return false;

    // Only the existing trusted local control API may grant Human authority.
    if (who == wininspect::ControllerType::Human) {
      controller_ = who;
      controller_id_ = id;
      controller_origin_ = ControllerOrigin::LocalHuman;
      control_since_ = std::chrono::steady_clock::now();
      local_input_detected_ = false;
      advance_generation(authority_generation_);
      return true;
    }

    // Sticky local takeover and human-only mode cannot be bypassed by origin.
    if (local_input_detected_.load() || operation_mode_ == "human")
      return false;
    if (who != wininspect::ControllerType::Agent &&
        who != wininspect::ControllerType::Script)
      return false;
    if (id.empty())
      return false;
    // Matching owner ID is insufficient when the transport origin differs.
    if (controller_ != wininspect::ControllerType::None &&
        (controller_ != who || controller_id_ != id ||
         controller_origin_ != origin))
      return false;

    controller_ = who;
    controller_id_ = id;
    controller_origin_ = origin;
    control_since_ = std::chrono::steady_clock::now();
    local_input_detected_ = false;
    advance_generation(authority_generation_);
    return true;
  }

  bool ControlManager::revoke_mtls_control_for_policy_change()
  {
    // Policy invalidation is not evidence of physical Human input. This
    // mutex also fences native execute_if_current() actions.
    std::lock_guard<std::mutex> lk(mu_);
    if ((controller_ != wininspect::ControllerType::Agent &&
         controller_ != wininspect::ControllerType::Script) ||
        controller_origin_ != ControllerOrigin::MutualTls)
      return false;
    controller_ = wininspect::ControllerType::None;
    controller_id_.clear();
    controller_origin_ = ControllerOrigin::Unbound;
    advance_generation(authority_generation_);
    return true;
  }

  bool ControlManager::release_control(wininspect::ControllerType who, const std::string& id)
  {
    return release_control_with_origin(who, id, ControllerOrigin::OtherTrusted);
  }

  bool ControlManager::release_control_mtls(wininspect::ControllerType who,
                                            const std::string& id)
  {
    if (who != wininspect::ControllerType::Agent &&
        who != wininspect::ControllerType::Script)
      return false; // Remote policy cannot release Human.
    return release_control_with_origin(who, id, ControllerOrigin::MutualTls);
  }

  bool ControlManager::release_control_with_origin(wininspect::ControllerType who,
                                                    const std::string& id,
                                                    ControllerOrigin origin)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (who != wininspect::ControllerType::Human &&
        who != wininspect::ControllerType::Agent &&
        who != wininspect::ControllerType::Script)
      return false;
    if (who != wininspect::ControllerType::Human && id.empty())
      return false;
    // Do not mistake an empty manager for permission to mutate another lease.
    if (controller_ == wininspect::ControllerType::None)
      return true;

    if (who == wininspect::ControllerType::Human) {
      if (origin != ControllerOrigin::OtherTrusted)
        return false;
      controller_ = wininspect::ControllerType::None;
      controller_id_.clear();
      controller_origin_ = ControllerOrigin::Unbound;
      advance_generation(authority_generation_);
      return true;
    }

    // Both the exact minted ID and its typed granting origin must match.
    if (who == controller_ && id == controller_id_ &&
        origin == controller_origin_) {
      controller_ = wininspect::ControllerType::None;
      controller_id_.clear();
      controller_origin_ = ControllerOrigin::Unbound;
      advance_generation(authority_generation_);
      return true;
    }
    return false;
  }

  wininspect::ControllerType ControlManager::current_controller() const
  {
    std::lock_guard<std::mutex> lk(mu_);
    return controller_;
  }

  ControllerOrigin ControlManager::current_controller_origin() const
  {
    std::lock_guard<std::mutex> lk(mu_);
    return controller_origin_;
  }

  wininspect::json::Object ControlManager::get_status() const
  {
    std::lock_guard<std::mutex> lk(mu_);
    wininspect::json::Object o;
    o["controller"] = wininspect::controller_type_str(controller_);
    o["controller_id"] = controller_id_;
    o["operation_mode"] = operation_mode_;
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::steady_clock::now() - control_since_)
                       .count();
    o["control_duration_sec"] = (double)elapsed;
    o["local_input_detected"] = local_input_detected_.load();
    return o;
  }

  void ControlManager::log_action(const std::string& method, const wininspect::json::Object& params,
                                  bool ok, int64_t duration_ms)
  {
    std::lock_guard<std::mutex> lk(mu_);
    wininspect::AuditEntry entry;
    entry.seq = next_seq_++;
    auto now = std::chrono::system_clock::now();
    entry.timestamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    entry.controller = wininspect::controller_type_str(controller_);
    entry.controller_id = controller_id_;
    entry.method = method;
    entry.params = params;
    entry.ok = ok;
    entry.duration_ms = duration_ms;
    audit_log_.push_back(std::move(entry));

    // Trim to max size
    while (audit_log_.size() > max_audit_entries_)
      audit_log_.erase(audit_log_.begin());
  }

  wininspect::json::Array ControlManager::get_audit_log(size_t max_entries) const
  {
    std::lock_guard<std::mutex> lk(mu_);
    wininspect::json::Array arr;
    size_t start = audit_log_.size() > max_entries ? audit_log_.size() - max_entries : 0;
    for (size_t i = start; i < audit_log_.size(); i++) {
      const auto& e = audit_log_[i];
      wininspect::json::Object o;
      o["seq"] = (double)e.seq;
      o["timestamp"] = (double)e.timestamp;
      o["controller"] = e.controller;
      o["controller_id"] = e.controller_id;
      o["method"] = e.method;
      o["ok"] = e.ok;
      o["duration_ms"] = (double)e.duration_ms;
      arr.push_back(o);
    }
    return arr;
  }

  void ControlManager::set_operation_mode(const std::string& mode)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if ((mode == "auto" || mode == "hybrid" || mode == "human") &&
        operation_mode_ != mode) {
      operation_mode_ = mode;
      advance_generation(authority_generation_);
    }
  }

  std::string ControlManager::get_operation_mode() const
  {
    std::lock_guard<std::mutex> lk(mu_);
    return operation_mode_;
  }

  void ControlManager::save_audit_log(const std::string& path)
  {
    // Copy entries under lock, then serialize + write without lock
    std::vector<wininspect::AuditEntry> entries;
    {
      std::lock_guard<std::mutex> lk(mu_);
      entries = audit_log_;
    }
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
      LOG_ERROR("Failed to open audit log: " + path);
      return;
    }
    for (const auto& e : entries) {
      wininspect::json::Object o;
      o["seq"] = (double)e.seq;
      o["timestamp"] = (double)e.timestamp;
      o["controller"] = e.controller;
      o["controller_id"] = e.controller_id;
      o["method"] = e.method;
      o["ok"] = e.ok;
      o["duration_ms"] = (double)e.duration_ms;
      out << wininspect::json::dumps(o) << "\n";
    }
  }

  void ControlManager::load_audit_log(const std::string& path)
  {
    std::lock_guard<std::mutex> lk(mu_);
    std::ifstream f(path);
    if (!f.is_open())
      return;

    audit_log_.clear();
    next_seq_ = 1;
    std::string line;
    while (std::getline(f, line)) {
      if (line.empty())
        continue;
      try {
        auto val = wininspect::json::parse(line);
        if (!val.is_obj())
          continue;
        auto& o = val.as_obj();
        wininspect::AuditEntry e;
        auto it = o.find("seq");
        if (it != o.end() && it->second.is_num())
          e.seq = (uint64_t)it->second.as_num();
        it = o.find("timestamp");
        if (it != o.end() && it->second.is_num())
          e.timestamp = (int64_t)it->second.as_num();
        it = o.find("controller");
        if (it != o.end() && it->second.is_str())
          e.controller = it->second.as_str();
        it = o.find("controller_id");
        if (it != o.end() && it->second.is_str())
          e.controller_id = it->second.as_str();
        it = o.find("method");
        if (it != o.end() && it->second.is_str())
          e.method = it->second.as_str();
        it = o.find("ok");
        if (it != o.end() && it->second.is_bool())
          e.ok = it->second.as_bool();
        it = o.find("duration_ms");
        if (it != o.end() && it->second.is_num())
          e.duration_ms = (int64_t)it->second.as_num();
        audit_log_.push_back(std::move(e));
      }
      catch (...) { /* skip malformed lines */
      }
    }

    // Restore next_seq
    for (const auto& e : audit_log_) {
      if (e.seq >= next_seq_)
        next_seq_ = e.seq + 1;
    }
  }

  bool ControlManager::can_inject_input() const
  {
    std::lock_guard<std::mutex> lk(mu_);
    // A mode is a policy ceiling, never an implicit desktop-control lease.
    if (operation_mode_ == "human" || local_input_detected_.load())
      return false;
    return controller_ == wininspect::ControllerType::Agent ||
           controller_ == wininspect::ControllerType::Script;
  }

  bool ControlManager::snapshot_input_lease(InputLease& out) const
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (authority_generation_ == 0 || local_input_detected_.load() ||
        operation_mode_ == "human" || controller_id_.empty() ||
        (controller_ != wininspect::ControllerType::Agent &&
         controller_ != wininspect::ControllerType::Script))
      return false;
    out = InputLease{controller_, controller_id_, authority_generation_, controller_origin_};
    return true;
  }

  bool ControlManager::execute_if_current(const InputLease& lease,
                                          const std::function<void()>& action)
  {
    if (!action)
      return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (authority_generation_ == 0 || lease.generation == 0 ||
        lease.generation != authority_generation_ ||
        lease.owner_id.empty() || lease.owner_id != controller_id_ ||
        lease.controller != controller_ ||
        lease.origin != controller_origin_ ||
        operation_mode_ == "human" || local_input_detected_.load() ||
        (controller_ != wininspect::ControllerType::Agent &&
         controller_ != wininspect::ControllerType::Script))
      return false;
    // Serialize the last authority check with the bounded actuator call.
    // Reentrant ControlManager calls from action would deadlock.
    action();
    return true;
  }

  void ControlManager::notify_local_input()
  {
    // Local takeover waits for a bounded native action already holding mu_.
    // After this returns, no previous generation can begin new input.
    std::lock_guard<std::mutex> lk(mu_);
    local_input_detected_ = true;
    advance_generation(authority_generation_);
    if (controller_ != wininspect::ControllerType::Human &&
        controller_ != wininspect::ControllerType::None) {
      controller_ = wininspect::ControllerType::None;
      controller_id_.clear();
      controller_origin_ = ControllerOrigin::Unbound;
    }
  }

} // namespace wininspectd
