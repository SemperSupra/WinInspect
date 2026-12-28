#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <algorithm>
#include <mutex>
#include <map>
#include <set>
#include <list>
#include <string>
#include <chrono>
#include <atomic>
#include <thread>
#include <vector>
#include <set>
#include <memory>
#include "wininspect/types.hpp"
#include "wininspect/observer.hpp"
#include "wininspect/network_config.hpp"
#include "snapshot_retention.hpp"
#include "snapshot_pin.hpp"
#include "control_manager.hpp"
#include "physical_input_monitor.hpp"

namespace wininspectd { class PhysicalInputMonitor; }

// Thread handle with completion flag for safe lifecycle tracking.
struct ThreadHandle
{
  std::thread t;
  std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
};

namespace wininspect {

  struct ServerState
  {
    std::mutex snapshots_mu; // protects snaps, pinned_counts, lru_order, snap_counter, sessions
    // Assigned before accepting requests; immutable for the daemon lifetime.
    std::string snapshot_epoch;
    std::uint64_t snap_counter = 1;
    std::map<std::string, std::shared_ptr<Snapshot>> snaps;
    std::map<std::string, int> pinned_counts;
    std::list<std::string> lru_order; // LRU: front is oldest, back is newest

    // Client thread tracking (completed threads cleaned by periodic sweep)
    std::list<ThreadHandle> client_threads;
    std::mutex thread_mu; // protects client_threads

    // Single native WinEvent source shared by all framed RPC client engines.
    // Strictly read-only: does not grant a desktop lease or target identity.
    ObserverService observer;

    // Event Sequencing
    std::atomic<std::uint64_t> event_counter{1};
    std::vector<Event> event_log;
    size_t max_event_log = 1000;

    // Configurable limits
    size_t max_snapshots = 1000;
    size_t max_sessions = 256;
    size_t max_mem_read_size = 1024 * 1024;      // 1MB default
    size_t max_response_size = 64 * 1024 * 1024; // 64MB default
    int uia_depth = 5;
    int service_timeout_sec = 30;
    int max_connections = 32;
    int session_ttl_sec = 3600; // 1 hour default
    std::atomic<int> active_connections{0};

    // Temporal limits
    int request_timeout_ms = 5000; // 5s watchdog
    int poll_interval_ms = 100;
    int max_wait_ms = 30000;   // 30s max for long polls
    int discovery_port = 1986; // Discovery UDP port
    int rate_limit_ms = 0;
    std::chrono::steady_clock::time_point last_accept_time;

    struct PersistentSession
    {
      std::string last_snap_id;
      bool subscribed = false;
      std::chrono::steady_clock::time_point last_activity;
    };
    std::map<std::string, PersistentSession> sessions;
    // Method authorization sets
    bool pilot_read_only = false; // fixed before listeners start
    std::set<std::string> allow_methods; // empty = all allowed
    std::set<std::string> deny_methods;  // empty = none denied

    // Network configuration (loaded at startup)
    NetworkConfig net_config;
    // IP access control (CIDR notation)
    std::vector<std::string> allow_cidrs; // empty = all allowed
    std::vector<std::string> deny_cidrs;  // empty = none denied

    // Daemon lifecycle state with explicit phases
    enum class State : uint8_t { Init, Starting, Running, Draining, Stopped, Failed };
    State daemon_state = State::Init;
    std::mutex daemon_state_mu; // protects daemon_state

    /// Convert DaemonState to string for API responses (daemon.status)
    static const char* state_str(State s) {
      switch (s) {
        case State::Init:     return "init";
        case State::Starting: return "starting";
        case State::Running:  return "running";
        case State::Draining: return "draining";
        case State::Stopped:  return "stopped";
        case State::Failed:   return "failed";
        default:              return "unknown";
      }
    }

    // Shared control state machine (accessible from both TCP and named pipe transports)
    std::unique_ptr<wininspectd::ControlManager> control;
    // Process-owned, single observer shared by all transport engines.
    // healthy() covers hook registration and pump heartbeat, not silent
    // low-level hook removal. Missing/unhealthy => remote input denied.
    std::shared_ptr<wininspectd::PhysicalInputMonitor> physical_input;
  };

  // RAII guard for snapshot pinning. Pins on construction, unpins on destruction.
  // Prevents pinned_counts leaks when exception/break paths skip manual unpin.
  // Move-only — copy would double-unpin.
  using PinGuard = SnapshotPin<ServerState, Snapshot>;

  struct ClientSession
  {
    SessionID id;
    bool authenticated = false;
    // Non-empty ONLY after a verified key and integrity-protected TCP/TLS
    // handshake. Deliberately distinct from caller-supplied session_id or id.
    std::string authority_principal;
    // Server-assigned after verified mTLS leaf cert fingerprint matches
    // an explicitly provisioned role allowlist, never caller JSON.
    std::string authorized_controller_role;
    // Assigned by the trusted transport handler after mTLS peer verification
    // and fingerprint-to-role policy check, never deserialized from RPC JSON.
    wininspectd::ControllerOrigin authority_origin =
        wininspectd::ControllerOrigin::Unbound;
    // Per-connection physical-input watermark captured at a successful
    // controller acquisition. No watermark means input fails closed.
    std::uint64_t input_observer_epoch = 0;
    bool input_observer_armed_at_take = false;
    std::string last_snap_id;
    bool subscribed = false;
  };

} // namespace wininspect
