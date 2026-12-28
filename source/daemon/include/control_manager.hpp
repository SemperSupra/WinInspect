#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/types.hpp"
#include "wininspect/tinyjson.hpp"
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <chrono>
#include <cstdint>
#include <functional>

namespace wininspectd {

  // Authority origin is assigned by the trusted transport adapter, not by
  // caller RPC parameters or a syntactically shaped principal string.
  enum class ControllerOrigin : std::uint8_t {
    Unbound = 0,
    OtherTrusted = 1,
    MutualTls = 2,
    LocalHuman = 3
  };

  /// Tracks who is in control of the daemon and maintains an audit log.
  class ControlManager
  {
  public:
    ControlManager();
    ~ControlManager();

    /// Take control. Returns false if cannot take (e.g., human won't release).
    [[nodiscard]] bool take_control(wininspect::ControllerType who, const std::string& id = "");

    // Internal TLS transport adapter only, called after X509 verification and
    // fingerprint->role authorization. This records an immutable typed source.
    [[nodiscard]] bool take_control_mtls(wininspect::ControllerType who,
                                         const std::string& id);

    /// Release control. Agents/scripts must supply the exact nonempty,
    /// connection-bound principal; an empty/default id never grants wildcard
    /// release. Trusted local Human may release any controller.
    [[nodiscard]] bool release_control(wininspect::ControllerType who, const std::string& id = "");
    [[nodiscard]] bool release_control_mtls(wininspect::ControllerType who,
                                            const std::string& id);

    /// Get current control state as JSON.
    wininspect::json::Object get_status() const;

    /// Log an action to the audit trail.
    void log_action(const std::string& method, const wininspect::json::Object& params, bool ok,
                    int64_t duration_ms);

    /// Get audit log (newest first, up to max_entries).
    wininspect::json::Array get_audit_log(size_t max_entries = 100) const;

    /// Set operation mode.
    void set_operation_mode(const std::string& mode); // "auto", "hybrid", "human"
    std::string get_operation_mode() const;
    void set_max_entries(size_t max) { max_audit_entries_ = max; }

    /// Check if an agent/script can perform input injection.
    [[nodiscard]] bool can_inject_input() const;

    // Internal-only, trusted-origin lease primitive. Never derive the owner
    // identity from unauthenticated request parameters.
    struct InputLease {
      wininspect::ControllerType controller;
      std::string owner_id;
      std::uint64_t generation;
      ControllerOrigin origin = ControllerOrigin::Unbound;
    };

    // Capture the currently-held controller and generation.
    // Call only after authenticated transport identity is bound to owner_id.
    [[nodiscard]] bool snapshot_input_lease(InputLease& out) const;

    // Run one bounded native input operation under the same mutex that fences
    // local takeover and controller transitions. The callable must never
    // re-enter ControlManager, and must be short-lived.
    [[nodiscard]] bool execute_if_current(const InputLease& lease,
                                          const std::function<void()>& action);

    /// Trusted mTLS listener only: revoke a current Agent/Script when its
    /// recorded immutable ControllerOrigin is MutualTls. Never infer origin
    /// from a string or let a mTLS role policy evict another transport/Human.
    /// Serialize with final native input under mu_ and advance generation.
    [[nodiscard]] bool revoke_mtls_control_for_policy_change();

    /// Notify that local input was detected (human took over).
    void notify_local_input();

    /// Get current controller type (None, Human, Agent, Script).
    wininspect::ControllerType current_controller() const;
    [[nodiscard]] ControllerOrigin current_controller_origin() const;

    /// Persist audit log to a JSON-lines file.
    void save_audit_log(const std::string& path);

    /// Load audit log from a JSON-lines file.
    void load_audit_log(const std::string& path);

  private:
    [[nodiscard]] bool take_control_with_origin(wininspect::ControllerType who,
                                                const std::string& id,
                                                ControllerOrigin origin);
    [[nodiscard]] bool release_control_with_origin(wininspect::ControllerType who,
                                                   const std::string& id,
                                                   ControllerOrigin origin);
    mutable std::mutex mu_;
    wininspect::ControllerType controller_{wininspect::ControllerType::None};
    std::string controller_id_;
    ControllerOrigin controller_origin_{ControllerOrigin::Unbound};
    std::chrono::steady_clock::time_point control_since_;
    std::vector<wininspect::AuditEntry> audit_log_;
    uint64_t next_seq_ = 1;
    std::string operation_mode_ = "hybrid";
    size_t max_audit_entries_ = 10000;
    std::atomic<bool> local_input_detected_{false};
    std::uint64_t authority_generation_ = 1; // protected by mu_; 0 is invalid
  };

} // namespace wininspectd
