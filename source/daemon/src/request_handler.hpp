#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

// Shared request-processing logic for pipe, TCP, and HTTP handlers.
// Eliminates duplicated code between transports. Each transport handles
// only framing/encryption; all protocol logic lives here.

#ifdef _WIN32
#include <winsock2.h>
#endif

#include "server_state.hpp"
#include "wininspect/core.hpp"
#include "wininspect/pilot_policy.hpp"
#include "wininspect/compress.hpp"
#include "wininspect/logger.hpp"

using namespace wininspect;

namespace wininspectd {

  // A failed admission never advances a subscription baseline.
  inline void snapshot_limit_response(CoreResponse& resp)
  {
    resp.ok = false;
    resp.result = json::Null{};
    resp.error_code = "E_SNAPSHOT_LIMIT";
    resp.error_message = "snapshot capacity unavailable; retry after outstanding requests finish";
  }

  inline void snapshot_missing_response(CoreResponse& resp, const ServerState& state,
                                        const std::string& sid)
  {
    resp.ok = false;
    resp.result = json::Null{};
    const bool evicted = snapshot_id_was_issued(sid, state.snap_counter);
    resp.error_code = evicted ? E_SNAPSHOT_EVICTED : "E_BAD_SNAPSHOT";
    resp.error_message = evicted ? "snapshot was evicted" : "unknown snapshot_id";
  }

  // ── Helper: parameter extraction ────────────────────────────────────────────
  static std::optional<std::string> rh_get_str(const json::Object& o, const std::string& k)
  {
    auto it = o.find(k);
    if (it != o.end() && it->second.is_str())
      return it->second.as_str();
    return std::nullopt;
  }
  static std::optional<double> rh_get_num(const json::Object& o, const std::string& k)
  {
    auto it = o.find(k);
    if (it != o.end() && it->second.is_num())
      return it->second.as_num();
    return std::nullopt;
  }

  // ── Response preparation ───────────────────────────────────────────────────
  // Prepares the wire-format response: applies size cap, optionally compresses.
  // Output: raw_out (wire bytes), was_compressed (true if compressed framing used).
  // Returns false if the connection should close (write error).
  inline bool prepare_response(const CoreResponse& resp, bool canonical, size_t max_response_size,
                               bool encrypted, bool compress_responses, std::string& raw_out,
                               bool& was_compressed)
  {
    raw_out = serialize_response_json(resp, canonical);
    was_compressed = false;

    // Enforce response size cap
    if (raw_out.size() > max_response_size) {
      CoreResponse capped = resp;
      capped.ok = false;
      capped.error_code = "E_RESPONSE_TOO_LARGE";
      capped.error_message = "response exceeds limit";
      raw_out = serialize_response_json(capped, canonical);
    }

    // Compress large plaintext responses (threshold: 1KB)
    // Encrypted path uses its own framing; compression skipped for encrypted.
    if (!encrypted && compress_responses && raw_out.size() > 1024 &&
        raw_out.size() <= wininspect::MAX_MESSAGE_SIZE) {
      std::vector<uint8_t> raw(raw_out.begin(), raw_out.end());
      auto compressed = wininspect::compress(raw);
      if (!compressed.empty() && compressed.size() + 4 < raw.size()) {
        const auto header = wininspect::compressed_frame_header(
            static_cast<uint32_t>(compressed.size()), static_cast<uint32_t>(raw.size()));
        raw_out.assign(reinterpret_cast<const char*>(header.data()), header.size());
        raw_out.append((const char*)compressed.data(), compressed.size());
        was_compressed = true;
      }
    }
    return true;
  }

  // ── Main request processor ─────────────────────────────────────────────────
  // Processes one protocol request. Handles session, snapshot, events, control,
  // auth, capabilities, and dispatch. Transport-specific framing is handled by
  // the caller.
  //
  // Parameters:
  //   json_req          — raw JSON request string
  //   core              — CoreEngine for method dispatch
  //   st                — shared ServerState
  //   backend           — IBackend for system operations
  //   session           — per-connection session state (in/out)
  //   read_only         — if true, block mutating methods
  //   no_clipboard      — if true, block clipboard methods
  //   require_auth      — if true, require authentication
  //   auth_keys_data    — authorized public keys
  //   version_checked   — per-connection flag, set true after first version check
  //   compress_responses — per-connection flag, set true if client opts in to the local codec
  //   resp              — output: the CoreResponse
  //   canonical         — output: whether client requested canonical format
  //   pin_guard         — output: manages snapshot pin lifetime
  //   close_connection  — output: if true, caller should close connection
  //
  // Returns false only if json_req is malformed (parse error).
  inline bool process_request(const std::string& json_req, CoreEngine& core, ServerState* st,
                              IBackend* backend, ClientSession& session, bool read_only,
                              bool no_clipboard, bool require_auth,
                              const std::string& auth_keys_data, bool& version_checked,
                              bool& compress_responses, CoreResponse& resp, bool& canonical,
                              PinGuard& pin_guard, bool& close_connection)
  {

    close_connection = false;
    resp.ok = true;
    resp.result = json::Null{};

    try {
      auto req = parse_request_json(json_req);
      resp.id = req.id;

      // ── Protocol version check (once per connection) ─────────────────────
      if (!version_checked) {
        const auto it_ver = req.params.find("protocol_version");
        // v0.5 has an incompatible UIA wire shape. Require explicit
        // first-message negotiation; never mark a rejected request checked.
        if (it_ver == req.params.end() || !it_ver->second.is_str() ||
            it_ver->second.as_str() != PROTOCOL_VERSION) {
          resp.ok = false;
          resp.error_code = "E_PROTOCOL_VERSION";
          resp.error_message = std::string("expected protocol_version ") +
                               std::string(PROTOCOL_VERSION);
          close_connection = true;
          return true;
        }
        version_checked = true;
      }

      // Negotiate optional compression only on an accepted version.
      // A version error is always a plain framed JSON diagnostic.
      auto it_enc = req.params.find("accept_encoding");
      const auto encoding = wininspect::compression_encoding();
      if (!encoding.empty() && it_enc != req.params.end() && it_enc->second.is_str() &&
          it_enc->second.as_str() == encoding) {
        compress_responses = true;
      }

      // ── Auth check (pipe: already authed in handle_client) ───────────────
      if (!session.authenticated && req.method != "hello") {
        LOG_WARN("Unauthorized request attempted: " + req.method);
        resp.ok = false;
        resp.error_code = "E_UNAUTHORIZED";
        resp.error_message = "authentication required";
        return true;
      }

      // Pilot policy must precede session restoration, subscriptions and control.
      // The transport handshake is separate from application methods.
      if (st->pilot_read_only &&
          (!session.authenticated || !read_only || !no_clipboard ||
           req.params.count("session_id") != 0 || !pilot_method_allowed(req.method))) {
        resp.ok = false;
        resp.error_code = "E_ACCESS_DENIED";
        resp.error_message = "outside pilot scope";
        return true;
      }

      // ── Session management ───────────────────────────────────────────────
      auto itsid = req.params.find("session_id");
      if (itsid != req.params.end() && itsid->second.is_str()) {
        std::string sid_str = itsid->second.as_str();
        std::lock_guard<std::mutex> lk(st->snapshots_mu);
        if (st->sessions.size() >= st->max_sessions && !st->sessions.count(sid_str)) {
          resp.ok = false;
          resp.error_code = "E_TOO_MANY_SESSIONS";
          resp.error_message = "session limit reached";
          return true;
        }
        if (st->sessions.count(sid_str)) {
          auto& ps = st->sessions[sid_str];
          session.id = SessionID(sid_str);
          session.last_snap_id = ps.last_snap_id;
          session.subscribed = ps.subscribed;
          ps.last_activity = std::chrono::steady_clock::now();
        }
        else {
          session.id = SessionID(sid_str);
          st->sessions[sid_str] = {"", false, std::chrono::steady_clock::now()};
        }
      }

      // ── events.subscribe ─────────────────────────────────────────────────
      if (req.method == "events.subscribe") {
        std::string sid;
        {
          auto snap = backend->capture_snapshot();
          std::lock_guard<std::mutex> lk(st->snapshots_mu);
          sid = retain_snapshot_locked(*st, std::make_shared<Snapshot>(std::move(snap)));
          if (sid.empty()) {
            snapshot_limit_response(resp);
            return true;
          }
          session.subscribed = true;
          session.last_snap_id = sid;
          if (!session.id.empty()) {
            st->sessions[session.id.val].subscribed = true;
            st->sessions[session.id.val].last_snap_id = sid;
          }
        }
        json::Object o;
        o["subscribed"] = true;
        o["snapshot_id"] = sid;
        resp.ok = true;
        resp.result = o;
        return true;
      }

      // ── events.unsubscribe ───────────────────────────────────────────────
      if (req.method == "events.unsubscribe") {
        session.subscribed = false;
        session.last_snap_id.clear();
        if (!session.id.empty()) {
          std::lock_guard<std::mutex> lk(st->snapshots_mu);
          if (st->sessions.count(session.id.val)) {
            st->sessions[session.id.val].subscribed = false;
            st->sessions[session.id.val].last_snap_id.clear();
          }
        }
        json::Object o;
        o["unsubscribed"] = true;
        resp.ok = true;
        resp.result = o;
        return true;
      }

      // ── Control methods (shared via ServerState) ─────────────────────────
      if (st->control) {
        if (req.method == "control.take") {
          const auto who_s = rh_get_str(req.params, "controller").value_or("");
          // An authenticated RPC session is not automatically authorized to
          // claim local Human authority. Only a cryptographically verified,
          // connection-bound principal may acquire an agent/script controller.
          if (session.authority_principal.empty() ||
              session.authority_origin != wininspectd::ControllerOrigin::MutualTls ||
              session.authorized_controller_role.empty() ||
              who_s != session.authorized_controller_role ||
              (who_s != "agent" && who_s != "script")) {
            resp.ok = false;
            resp.error_code = "E_CONTROL_UNTRUSTED_PRINCIPAL";
            resp.error_message = "trusted agent/script principal required";
            return true;
          }
          const auto who = wininspect::controller_type_from_str(who_s);
          // Never trust the JSON 'id' field for controller ownership.
          // Capture the sensor watermark BEFORE the grant; an event delivered
          // while acquisition is in progress must invalidate future input.
          const bool observer_healthy =
              st->physical_input && st->physical_input->healthy() &&
              st->physical_input->physical_events() ==
                  st->physical_input->processed_events();
          const auto observer_epoch = st->physical_input
              ? st->physical_input->physical_events() : std::uint64_t{0};
          const auto ok = st->control->take_control_mtls(who, session.authority_principal);
          if (!ok) {
            resp.ok = false;
            resp.error_code = "E_CONTROL_DENIED";
            resp.error_message = "cannot take control";
            return true;
          }
          // These are per-connection values, never supplied by the client.
          session.input_observer_armed_at_take = observer_healthy;
          session.input_observer_epoch = observer_epoch;
          json::Object o;
          o["controller"] = who_s;
          o["ok"] = ok;
          resp.ok = true;
          resp.result = o;
          return true;
        }
        if (req.method == "control.release") {
          const auto who_s = rh_get_str(req.params, "controller").value_or("");
          if (session.authority_principal.empty() ||
              session.authority_origin != wininspectd::ControllerOrigin::MutualTls ||
              session.authorized_controller_role.empty() ||
              who_s != session.authorized_controller_role ||
              (who_s != "agent" && who_s != "script")) {
            resp.ok = false;
            resp.error_code = "E_CONTROL_UNTRUSTED_PRINCIPAL";
            resp.error_message = "trusted agent/script principal required";
            return true;
          }
          const auto who = wininspect::controller_type_from_str(who_s);
          // A fabricated or empty 'id' cannot release another controller.
          const bool released =
              st->control->release_control_mtls(who, session.authority_principal);
          if (!released) {
            resp.ok = false;
            resp.error_code = "E_CONTROL_DENIED";
            resp.error_message = "controller is owned by another principal";
            return true;
          }
          session.input_observer_armed_at_take = false;
          session.input_observer_epoch = 0;
          json::Object o;
          o["ok"] = true;
          resp.ok = true;
          resp.result = o;
          return true;
        }
        if (req.method == "control.status") {
          auto status = st->control->get_status();
          const bool pumping = st->physical_input &&
              st->physical_input->healthy();
          const bool pending = st->physical_input &&
              st->physical_input->physical_events() !=
                  st->physical_input->processed_events();
          // Status is diagnostic only; a heartbeat does not prove Windows
          // low-level hooks were not silently removed by the OS.
          status["physical_hooks_pumping"] = pumping;
          status["physical_event_pending"] = pending;
          status["connection_observer_armed"] =
              session.input_observer_armed_at_take;
          resp.ok = true;
          resp.result = status;
          return true;
        }
        if (req.method == "control.setMode") {
          // The verified agent/script key is not an operator/admin credential.
          // Until an authenticated operator role exists, remote mode changes
          // must fail closed rather than letting a caller disable human policy.
          resp.ok = false;
          resp.error_code = "E_CONTROL_OPERATOR_REQUIRED";
          resp.error_message = "operator authorization unavailable";
          return true;
        }
        if (req.method == "control.auditLog") {
          auto max = (size_t)rh_get_num(req.params, "max").value_or(100);
          resp.ok = true;
          resp.result = st->control->get_audit_log(max);
          return true;
        }
      }

      // ── Clipboard gate ──────────────────────────────────────────────────
      if (no_clipboard && (req.method == "clipboard.read" || req.method == "clipboard.write")) {
        resp.ok = false;
        resp.error_code = "E_ACCESS_DENIED";
        resp.error_message = "clipboard access disabled (--no-clipboard)";
        return true;
      }

      // ── Method allow/deny ────────────────────────────────────────────────
      if (!st->allow_methods.empty() && !st->allow_methods.count(req.method)) {
        resp.ok = false;
        resp.error_code = "E_ACCESS_DENIED";
        resp.error_message = "method not in allow list";
        return true;
      }
      if (st->deny_methods.count(req.method)) {
        resp.ok = false;
        resp.error_code = "E_ACCESS_DENIED";
        resp.error_message = "method is denied";
        return true;
      }

      // ── session.terminate ────────────────────────────────────────────────
      if (req.method == "session.terminate") {
        if (!session.id.empty()) {
          std::lock_guard<std::mutex> lk(st->snapshots_mu);
          st->sessions.erase(session.id.val);
          session.id = SessionID("");
        }
        json::Object o;
        o["terminated"] = true;
        resp.ok = true;
        resp.result = o;
        return true;
      }

      // ── canonical format ────────────────────────────────────────────────
      auto itc = req.params.find("canonical");
      if (itc != req.params.end() && itc->second.is_bool())
        canonical = itc->second.as_bool();

      // ── Native Observer RPC — no legacy snapshot acquisition ─────────────
      // Authentication, protocol negotiation, allow/deny and canonical mode
      // have already been enforced above. These methods consume only the
      // process-owned read-only event ring; they must NOT capture HWND state,
      // create pinned snapshots, or conflate a stream with desktop control.
      if (st->pilot_read_only && (req.method == "daemon.health" ||
          req.method == "daemon.identity" || req.method == "daemon.capabilities")) {
        const Snapshot empty;
        resp = core.handle(req, empty);
        return true;
      }
      if (req.method == "observer.capabilities" || req.method == "observer.open" ||
          req.method == "observer.poll") {
        const Snapshot empty;
        resp = core.handle(req, empty);
        return true;
      }

      // ── snapshot.capture ─────────────────────────────────────────────────
      if (req.method == "snapshot.capture") {
        const auto scope = req.params.find("scoped");
        if (scope != req.params.end() && !scope->second.is_bool())
          throw std::runtime_error("scoped must be boolean");
        const bool scoped = scope != req.params.end() && scope->second.as_bool();
        if (scoped && !valid_snapshot_epoch(st->snapshot_epoch)) {
          resp.ok = false;
          resp.error_code = "E_SNAPSHOT_SCOPE";
          resp.error_message = "daemon lifetime scope unavailable";
          return true;
        }
        auto s = backend->capture_snapshot();
        std::string sid;
        {
          std::lock_guard<std::mutex> lk(st->snapshots_mu);
          sid = retain_snapshot_locked(*st, std::make_shared<Snapshot>(std::move(s)));
          if (sid.empty()) {
            snapshot_limit_response(resp);
            return true;
          }
        }
        json::Object o;
        o["snapshot_id"] = scoped ? scoped_snapshot_reference(st->snapshot_epoch, sid) : sid;
        resp.ok = true;
        resp.result = o;
        return true;
      }

      // ── Snapshot lookup for method dispatch ──────────────────────────────
      std::shared_ptr<Snapshot> snap;
      const Snapshot* old_ptr = nullptr;
      Snapshot old_storage;

      auto its = req.params.find("snapshot_id");
      if (its != req.params.end()) {
        if (!its->second.is_str()) throw std::runtime_error("snapshot_id must be string");
        const auto sid = resolve_snapshot_reference(its->second.as_str(), st->snapshot_epoch);
        if (sid.empty()) {
          resp.ok = false;
          resp.error_code = "E_BAD_SNAPSHOT";
          resp.error_message = "snapshot reference invalid for this daemon lifetime";
          return true;
        }
        const auto lookup = pin_guard.lookup_and_pin(*st, sid);
        if (!lookup.snapshot) {
          if (lookup.evicted) {
            resp.ok = false;
            resp.error_code = E_SNAPSHOT_EVICTED;
            resp.error_message = "snapshot was evicted";
          }
          else {
            resp.ok = false;
            resp.error_code = "E_BAD_SNAPSHOT";
            resp.error_message = "unknown snapshot_id";
          }
          return true;
        }
        snap = lookup.snapshot;
      }
      else {
        snap = std::make_shared<Snapshot>(backend->capture_snapshot());
      }

      // Old snapshot for diff-based methods
      auto itos = req.params.find("old_snapshot_id");
      if (itos != req.params.end()) {
        if (!itos->second.is_str()) throw std::runtime_error("old_snapshot_id must be string");
        const auto osid = resolve_snapshot_reference(itos->second.as_str(), st->snapshot_epoch);
        if (osid.empty()) {
          resp.ok = false;
          resp.error_code = "E_BAD_SNAPSHOT";
          resp.error_message = "old snapshot reference invalid for this daemon lifetime";
          return true;
        }
        std::lock_guard<std::mutex> lk(st->snapshots_mu);
        auto it = st->snaps.find(osid);
        if (it == st->snaps.end()) {
          snapshot_missing_response(resp, *st, osid);
          return true;
        }
        old_storage = *it->second;
        old_ptr = &old_storage;
      }
      else if (req.method == "events.poll" && !session.last_snap_id.empty()) {
        std::lock_guard<std::mutex> lk(st->snapshots_mu);
        auto it = st->snaps.find(session.last_snap_id);
        if (it == st->snaps.end()) {
          snapshot_missing_response(resp, *st, session.last_snap_id);
          return true;
        }
        old_storage = *it->second;
        old_ptr = &old_storage;
      }

      // ── Dispatch ─────────────────────────────────────────────────────────
      // Direct call (no std::async). Socket SO_RCVTIMEO provides safety:
      // if core.handle() hangs, the connection will eventually time out.
      // std::async adds ~2s thread creation overhead under Wine 9.x.
      resp = core.handle(req, *snap, old_ptr);

      // ── events.poll post-handle snapshot ─────────────────────────────────
      if (req.method == "events.poll" && resp.ok) {
        auto fresh = backend->capture_snapshot();
        std::string sid;
        {
          std::lock_guard<std::mutex> lk(st->snapshots_mu);
          sid = retain_snapshot_locked(*st, std::make_shared<Snapshot>(std::move(fresh)));
          if (sid.empty()) {
            snapshot_limit_response(resp);
            return true;
          }
          session.last_snap_id = sid;
          if (!session.id.empty())
            st->sessions[session.id.val].last_snap_id = sid;
        }
      }
    }
    catch (const std::exception& e) {
      resp.ok = false;
      resp.error_code = "E_BAD_REQUEST";
      resp.error_message = e.what();
      LOG_ERROR("Request failed: " + std::string(e.what()));
    }
    catch (...) {
      resp.ok = false;
      resp.error_code = "E_BAD_REQUEST";
      resp.error_message = "unexpected error";
    }
    return true;
  }

} // namespace wininspectd
