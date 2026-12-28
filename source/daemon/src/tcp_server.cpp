// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/base64.hpp"
#include "tcp_server.hpp"
#include "network_config.hpp"
#include "control_manager.hpp"
#include "wininspect/core.hpp"
#include "wininspect/logger.hpp"
#include "wininspect/crypto.hpp"
#include "wininspect/tls.hpp"
#include "wininspect/compress.hpp"
#include "wininspect/util_win32.hpp"
#include "request_handler.hpp"
#include "role_policy_freshness.hpp"

#ifdef _WIN32
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h> // tcp_keepalive, SIO_KEEPALIVE_VALS
#include <fstream>
#include <bcrypt.h>
#include <future>
#include <memory>
#include <set>
#include <map>
#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>

using namespace wininspect;

namespace wininspectd {

  // ── Winsock Init ────────────────────────────────────────────────────────────

  static struct WsaInit
  {
    WsaInit()
    {
      WSADATA wsd;
      ok = (WSAStartup(MAKEWORD(2, 2), &wsd) == 0);
    }
    ~WsaInit()
    {
      if (ok)
        WSACleanup();
    }
    bool ok = false;
  } wsa_init;

  // ── Socket Helpers ──────────────────────────────────────────────────────────

  // TLS-aware read: uses SSL_read when tls is non-null, recv otherwise.
  static bool socket_read_all(SOCKET s, void* buf, uint32_t len,
                              wininspect::TlsSession* tls = nullptr)
  {
    char* p = (char*)buf;
    if (tls && tls->is_initialized()) {
      // Never call the unbounded vector recv() for a framed read: one TLS
      // record may contain the length and multiple messages. Discarding any
      // "excess" decrypted data permanently desynchronizes the stream.
      return tls->recv_exact((uintptr_t)s, buf, len);
    }
    while (len > 0) {
      int r = recv(s, p, (int)len, 0);
      if (r <= 0)
        return false;
      p += r;
      len -= r;
    }
    return true;
  }

  // Sets TCP keepalive on a connected socket so dead peers are detected
  // before the 30-minute idle timeout. Uses 5s idle, 1s interval, 3 probes.
  static bool set_tcp_keepalive(SOCKET s)
  {
    // Enable SO_KEEPALIVE first
    char optval = 1;
    if (setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &optval, sizeof(optval)) != 0)
      return false;

    // Set keepalive parameters via WSAIoctl (Windows-specific)
    // onoff=1, keepalivetime=5000ms, keepaliveinterval=1000ms
    tcp_keepalive ka = {1, 5000, 1000};
    DWORD dwBytes = 0;
    if (WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof(ka), nullptr, 0, &dwBytes, nullptr, nullptr) !=
        0)
      return false;
    return true;
  }

  // TLS-aware write: uses SSL_write when tls is non-null, send otherwise.
  static bool socket_write_all(SOCKET s, const void* buf, uint32_t len,
                               wininspect::TlsSession* tls = nullptr)
  {
    const char* p = (const char*)buf;
    if (tls && tls->is_initialized()) {
      std::vector<uint8_t> data(p, p + len);
      return tls->send((uintptr_t)s, data);
    }
    while (len > 0) {
      int r = send(s, p, (int)len, 0);
      if (r <= 0)
        return false;
      p += r;
      len -= r;
    }
    return true;
  }

  static bool encrypted_send(SOCKET s, const std::string& plaintext, crypto::CryptoSession& cs)
  {
    auto ct = cs.encrypt(plaintext);
    if (ct.empty())
      return false;
    uint32_t flen = (uint32_t)ct.size();
    uint32_t flen_net = htonl(flen);
    return socket_write_all(s, &flen_net, 4) && socket_write_all(s, ct.data(), flen);
  }

  static bool encrypted_recv(SOCKET s, std::string& plaintext, crypto::CryptoSession& cs)
  {
    uint32_t flen = 0;
    uint32_t flen_net;
    if (!socket_read_all(s, &flen_net, 4))
      return false;
    flen = ntohl(flen_net);
    if (flen == 0 || flen > 10 * 1024 * 1024)
      return false;
    std::vector<uint8_t> ct(flen);
    if (!socket_read_all(s, ct.data(), flen))
      return false;
    plaintext = cs.decrypt(ct);
    return !plaintext.empty();
  }

  struct AuthContext
  {
    const std::string& keys_data;
    std::string identity;
    std::string sig_b64;
    std::vector<uint8_t> nonce;
  };

  static bool verify_identity(const AuthContext& ctx)
  {
    std::istringstream f(ctx.keys_data);
    std::string line;
    while (std::getline(f, line)) {
      if (line.empty() || line[0] == '#')
        continue;
      if (line.find(ctx.identity) != std::string::npos) {
        return crypto::verify_ssh_sig(ctx.nonce, ctx.sig_b64, line);
      }
    }
    return false;
  }

  // A socket has one owner at a time. A worker may transfer custody only
  // after the handler has entered and installed its own nonthrowing guard.
  class SocketCustodian final {
   public:
    explicit SocketCustodian(SOCKET socket) noexcept : socket_(socket) {}
    SocketCustodian(const SocketCustodian&) = delete;
    SocketCustodian& operator=(const SocketCustodian&) = delete;
    ~SocketCustodian() noexcept {
      if (socket_ != INVALID_SOCKET)
        (void)closesocket(socket_);
    }
    void release() noexcept { socket_ = INVALID_SOCKET; }

   private:
    SOCKET socket_;
  };

  // ── Client Handler ──────────────────────────────────────────────────────────

  static void handle_socket_client(SOCKET s, wininspect::ServerState* st,
                                   wininspect::IBackend* backend, std::string auth_keys,
                                   bool read_only, bool admin_logs, bool no_clipboard,
                                   wininspect::InstanceIdentity identity,
                                   int idle_timeout_ms = 1800000, bool audit_all = false,
                                   wininspect::TlsSession* tls = nullptr,
                                   const std::string& authorized_mtls_role = "",
                                   SocketCustodian* transferring_owner = nullptr,
                                   std::shared_ptr<const RolePolicyFreshness> role_policy_freshness = nullptr)
  {
    SocketCustodian handler_socket(s);
    if (transferring_owner)
      transferring_owner->release(); // Nonthrowing custody handoff.
    wininspect::CoInitGuard coinit;
    wininspect::CoreEngine core(backend);
    core.require_input_executor(true); // Deny until trusted bounded execution exists.
    core.set_admin_logs_enabled(admin_logs);
    core.set_read_only(read_only);
    core.set_observer(&st->observer);
    if (audit_all && st->control) {
      core.set_audit_hook([st](const CoreRequest& req, const CoreResponse& resp) {
        st->control->log_action(req.method, req.params, resp.ok, 0);
      });
    }

    // Use idle timeout from the start (Wine needs more time for BCrypt init)
    DWORD timeout = (DWORD)idle_timeout_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

    crypto::CryptoSession crypto;
    auto server_pubkey = crypto.generate_local_key();
    std::vector<uint8_t> nonce;

    // 1. Hello/Challenge with identity + ECDH
    json::Object challenge;
    challenge["type"] = "hello";
    challenge["version"] = std::string(PROTOCOL_VERSION);
    challenge["uuid"] = identity.uuid;
    challenge["name"] = identity.name;
    challenge["hostname"] = identity.hostname;
    if (!identity.ecdh_pubkey.empty())
      challenge["server_pubkey"] = identity.ecdh_pubkey;

    if (!auth_keys.empty()) {
      nonce.resize(32);
      if (BCryptGenRandom(nullptr, nonce.data(), (ULONG)nonce.size(),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LOG_ERROR("TCP: could not generate authenticated handshake nonce");
        return;
      }
      challenge["nonce"] = base64::encode(nonce);
      if (!server_pubkey.empty())
        challenge["pubkey"] = base64::encode(server_pubkey);
    }

    std::string cj = json::dumps(challenge);
    uint32_t clen = (uint32_t)cj.size();
    uint32_t clen_net = htonl(clen);
    if (!socket_write_all(s, &clen_net, 4, tls) || !socket_write_all(s, cj.data(), clen, tls)) {
      return;
    }

    // 2. Auth + Key Exchange
    // No caller-supplied identity is promoted to desktop control authority.
    // A unique server-issued principal is attached to the protected connection
    // only after signature verification and a TLS session are both established.
    std::string authority_principal;
    const bool verified_mtls = tls && tls->is_initialized() &&
                                tls->peer_authenticated();
    if (st->pilot_read_only && !verified_mtls)
      return;
    // A TLS connection is authorized ONLY by a verified client X.509 cert.
    // Keep legacy SSH signatures on non-mTLS transports for compatibility.
    if (!auth_keys.empty() && !verified_mtls) {
      uint32_t rlen = 0;
      uint32_t rlen_net;
      if (!socket_read_all(s, &rlen_net, 4, tls)) {
        return;
      }
      rlen = ntohl(rlen_net);
      // Bound untrusted pre-auth allocation and reject empty auth payloads.
      if (rlen == 0 || rlen > 64 * 1024) {
        return;
      }
      std::string resp_json;
      resp_json.resize(rlen);
      if (!socket_read_all(s, resp_json.data(), rlen, tls)) {
        return;
      }

      try {
        auto v = json::parse(resp_json).as_obj();
        if (v.at("version").as_str() != PROTOCOL_VERSION) {
          return;
        }
        AuthContext ctx{auth_keys, v.at("identity").as_str(), v.at("signature").as_str(), nonce};
        if (!verify_identity(ctx)) {
          return;
        }
        auto it_pk = v.find("pubkey");
        if (it_pk != v.end() && it_pk->second.is_str()) {
          auto client_pk = base64::decode(it_pk->second.as_str());
          if (!crypto.compute_shared_secret(client_pk))
            LOG_DEBUG("ECDH shared secret computation failed");
        }
      }
      catch (...) {
        return;
      }

      // A successfully signed SSH challenge on plaintext TCP does not grant
      // desktop control, because that channel is not mutually authenticated.

      json::Object status;
      status["type"] = "auth_status";
      status["ok"] = true;
      std::string sj = json::dumps(status);
      uint32_t slen = (uint32_t)sj.size();
      uint32_t slen_net = htonl(slen);
      if (!socket_write_all(s, &slen_net, 4, tls) || !socket_write_all(s, sj.data(), slen, tls)) {
        return;
      }
    }

    if (verified_mtls && authorized_mtls_role.empty()) {
      return; // CA trust is not itself agent/script authorization.
    }
    if (verified_mtls &&
        (!role_policy_freshness || !role_policy_freshness->current())) {
      LOG_WARN("mTLS TCP: role policy changed/unreadable; connection refused.");
      return;
    }
    if (verified_mtls) {
      // Stable cert identity + random connection scope prevents one socket
      // from acquiring or releasing a different socket's controller.
      const std::string digest = tls->peer_cert_sha256();
      std::vector<uint8_t> nonce_for_connection(32);
      if (digest.size() != 64 ||
          BCryptGenRandom(nullptr, nonce_for_connection.data(),
                          static_cast<ULONG>(nonce_for_connection.size()),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return;
      }
      authority_principal = "mtls:" + digest + ":" +
                            base64::encode(nonce_for_connection);
    }

    DWORD idle_timeout = (DWORD)idle_timeout_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&idle_timeout, sizeof(idle_timeout));

    // When TLS is active, skip per-frame AES-GCM encryption (TLS handles transport security)
    bool encrypted = tls && tls->is_initialized() ? false : crypto.is_initialized();
    bool compress_responses = false;
    bool version_checked = false;
    wininspect::ClientSession session; // persists across requests in one connection
    session.authenticated = true;      // RPC authentication, not control authority
    session.authority_principal = authority_principal; // empty for unbound plaintext TCP
    session.authorized_controller_role =
        verified_mtls ? authorized_mtls_role : std::string{};
    // Only the verified transport handler can assign this typed authority.
    session.authority_origin =
        verified_mtls ? wininspectd::ControllerOrigin::MutualTls
                      : wininspectd::ControllerOrigin::Unbound;

    // This guard runs even when a request processor throws; the socket
    // guard above closes the transport after lease cleanup. Never allow a
    // cleanup exception to escape while another exception is unwinding.
    struct ConnectionLeaseCleanup {
      wininspect::ServerState* state;
      const std::string* principal;
      wininspectd::ControllerOrigin origin;
      ~ConnectionLeaseCleanup() noexcept {
        if (!state || !state->control || !principal || principal->empty() ||
            origin != wininspectd::ControllerOrigin::MutualTls)
          return;
        try {
          (void)state->control->release_control_mtls(
              wininspect::ControllerType::Agent, *principal);
        } catch (...) {
          // Continue to revoke the other role rather than terminate.
        }
        try {
          (void)state->control->release_control_mtls(
              wininspect::ControllerType::Script, *principal);
        } catch (...) {
          // The daemon must not terminate during exception unwinding.
        }
      }
    } lease_cleanup{st, &session.authority_principal, session.authority_origin};

    // The connection-local principal is server-generated only after verified
    // SSH signature + TLS. Never inspect JSON id/controller as authority.
    core.set_input_executor(
        [st, &session, tls, role_policy_freshness,
          verified_principal = session.authority_principal](
            const CoreRequest& req, const std::function<void()>& action) {
          // Registration + pump liveness is required on every input call.
          // A missing, stopped, stale or never-armed monitor fails closed.
          if (!st->control || verified_principal.empty() || !action ||
              session.authority_origin != wininspectd::ControllerOrigin::MutualTls ||
              !tls || !tls->peer_authenticated() ||
              !role_policy_freshness || !role_policy_freshness->current() ||
              !st->physical_input ||
              !wininspectd::PhysicalInputMonitor::epoch_current(
                  session.input_observer_armed_at_take,
                  session.input_observer_epoch, st->physical_input->healthy(),
                  st->physical_input->physical_events(),
                  st->physical_input->processed_events()))
            return false;
          // Compound text/drag, hooks, window actuation and UIA invocation
          // remain disabled until they are decomposed into bounded primitives.
          if (req.method != "input.mouseClick" &&
              req.method != "input.keyPress")
            return false;
          wininspectd::ControlManager::InputLease lease{};
          if (!st->control->snapshot_input_lease(lease) ||
              lease.origin != wininspectd::ControllerOrigin::MutualTls ||
              lease.owner_id != verified_principal)
            return false;
          bool performed = false;
          const bool admitted = st->control->execute_if_current(lease, [&] {
            // Revalidate the monitor while holding the same final-actuation
            // fence. Hook loss cannot grant another input operation.
            if (tls && tls->peer_authenticated() &&
                role_policy_freshness && role_policy_freshness->current() &&
                 wininspectd::PhysicalInputMonitor::epoch_current(
                    session.input_observer_armed_at_take,
                    session.input_observer_epoch,
                    st->physical_input->healthy(),
                    st->physical_input->physical_events(),
                    st->physical_input->processed_events())) {
              action();
              performed = true;
            }
          });
          return admitted && performed;
        });

    while (true) {
      std::string json_req;
      if (encrypted) {
        if (!encrypted_recv(s, json_req, crypto))
          break;
      }
      else {
        uint32_t len = 0;
        uint32_t frame_len_net;
        if (!socket_read_all(s, &frame_len_net, 4, tls))
          break;
        len = ntohl(frame_len_net);

        // Check for compression flag in length field
        bool is_compressed = false;
        if (len & wininspect::FRAME_COMPRESSED_FLAG) {
          is_compressed = true;
          len &= ~wininspect::FRAME_COMPRESSED_FLAG;
          // Client shouldn't send compressed requests (requests are small)
          // But handle it gracefully by reading the compressed payload
        }

        if (len == 0 || len > 10 * 1024 * 1024)
          break;
        json_req.resize(len);
        if (!socket_read_all(s, json_req.data(), len, tls))
          break;

        // Decompress request if needed (clients may compress large requests)
        if (is_compressed) {
          auto decomp =
              wininspect::decompress(std::vector<uint8_t>(json_req.begin(), json_req.end()), len);
          if (decomp.empty())
            break;
          json_req.assign(decomp.begin(), decomp.end());
        }
      }
      // A verified leaf can expire during an active session. Refuse the
       // next request before dispatch; the connection's destructor releases
       // any Agent/Script lease bound to the invalidated mTLS identity.
       if (tls && (!tls->peer_authenticated() ||
           !role_policy_freshness || !role_policy_freshness->current())) {
         LOG_WARN("mTLS TCP: peer certificate or role policy invalid; closing session.");
         break;
       }
       // -- Process request via shared handler --------------------------
      // All protocol logic (session, snapshot, events, control, dispatch)
      // is in request_handler.hpp to eliminate duplication with pipe.
      wininspect::CoreResponse resp;
      bool canonical = false;
      wininspect::PinGuard pin_guard;
      bool close_connection = false;

      if (!process_request(json_req, core, st, backend, session, read_only, no_clipboard,
                           false, // TCP auth done via handshake
                           auth_keys, version_checked, compress_responses, resp, canonical,
                           pin_guard, close_connection)) {
        break; // Parse error; close connection
      }
      // A rejected v0.5 version carries a bounded error receipt; close
      // *after* sending it, not before serializing the response.
      // -- Prepare and send response ----------------------------------
      std::string raw_out;
      bool was_compressed = false;
      prepare_response(resp, canonical, st->max_response_size, encrypted, compress_responses,
                       raw_out, was_compressed);

      if (was_compressed) {
        // prepare_response already packed compressed framing
        if (!socket_write_all(s, raw_out.data(), (uint32_t)raw_out.size(), tls))
          break;
      }
      else if (encrypted) {
        if (!encrypted_send(s, raw_out, crypto))
          break;
      }
      else {
        uint32_t out_len = (uint32_t)raw_out.size();
        uint32_t out_len_net = htonl(out_len);
        if (!socket_write_all(s, &out_len_net, 4, tls) ||
            !socket_write_all(s, raw_out.data(), out_len, tls))
          break;
      }
      if (close_connection)
        break;
      // PinGuard RAII handles unpin automatically at end of iteration
    }
    // ConnectionLeaseCleanup revokes the verified principal on every exit.
  }

  // ── TcpServer Implementation ────────────────────────────────────────────────

  TcpServer::TcpServer(wininspect::ServerState* state, wininspect::IBackend* backend)
      : state_(state), backend_(backend)
  {
  }

  TcpServer::~TcpServer()
  {
    stop();
  }

  void TcpServer::stop()
  {
    for (auto sock : listen_socks_) {
      if (sock != 0)
        closesocket((SOCKET)sock);
    }
    listen_socks_.clear();
  }

  void TcpServer::start_tls(std::atomic<bool>* running, const wininspect::NetworkConfig& cfg,
                            const std::string& cert_pem, const std::string& key_pem,
                            const std::string& trusted_client_ca_pem,
                            const std::string& client_role_allowlist,
                            const std::string& client_role_allowlist_path,
                            bool read_only, bool admin_logs, bool no_clipboard)
  {
    if (cfg.tls_port <= 0)
      return;
    // The later htons((u_short)cfg.tls_port) conversion would truncate a
    // configured port above 65535 and can silently bind an unexpected
    // endpoint (65536 wraps to port zero). Refuse rather than reinterpret.
    if (cfg.tls_port > 65535) {
      LOG_ERROR("mTLS TCP: configured port is outside the TCP range.");
      return;
    }
    if (cert_pem.empty() || key_pem.empty() || trusted_client_ca_pem.empty() ||
        client_role_allowlist.empty()) {
      LOG_ERROR("mTLS TCP: cert/key/client CA and explicit role policy required.");
      return;
    }
    // Fail closed before exposing any listener when the provisioned policy
    // differs from the bytes used to construct this role authorization map.
    const std::shared_ptr<const RolePolicyFreshness> role_policy_freshness =
        std::make_shared<RolePolicyFreshness>(client_role_allowlist_path,
                                              client_role_allowlist);
    if (!role_policy_freshness->current()) {
      LOG_ERROR("mTLS TCP: role policy changed/unreadable before listener bind.");
      return;
    }
    // Validate the ENTIRE configured bind set before opening any socket.
    // The selector refuses unknown family values, embedded-NUL/malformed
    // addresses, IPv6-only and ambiguous IPv4 choices. No wildcard fallback:
    // 0.0.0.0 is possible only when explicitly configured by the operator.
    const auto configured_bind = select_mtls_ipv4_bind(cfg);
    if (!configured_bind) {
      LOG_ERROR("mTLS TCP: missing, malformed or ambiguous configured IPv4 bind.");
      return;
    }
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)cfg.tls_port);
    if (InetPtonA(AF_INET, configured_bind->c_str(), &addr.sin_addr) != 1) {
      LOG_ERROR("mTLS TCP: selected IPv4 bind failed numeric address parsing.");
      return;
    }

    // Fail closed on malformed or duplicate fingerprints. This is a narrow
    // first migration policy; a full typed certificate identity/role mapping
    // (e.g. URI SAN) can replace fingerprints after independent qualification.
    std::map<std::string, std::string> allowed_roles;
    std::istringstream authz_file(client_role_allowlist);
    std::string line;
    while (std::getline(authz_file, line)) {
      std::istringstream entry(line);
      std::string fingerprint, role, extra;
      if (!(entry >> fingerprint))
        continue;
      if (!fingerprint.empty() && fingerprint[0] == '#')
        continue;
      if (!(entry >> role) || (entry >> extra) || fingerprint.size() != 64 ||
          (role != "agent" && role != "script") ||
          !std::all_of(fingerprint.begin(), fingerprint.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
          }) || !allowed_roles.emplace(fingerprint, role).second) {
        LOG_ERROR("mTLS TCP: invalid or duplicate client role allowlist entry.");
        return;
      }
    }
    if (allowed_roles.empty()) {
      LOG_ERROR("mTLS TCP: refusing empty client role allowlist.");
      return;
    }
    // Reject invalid CA, server certificate, private key and TLS provider
    // BEFORE binding any network listener. Otherwise the port appears open
    // while every accepted connection is doomed to fail initialization.
    {
      wininspect::TlsSession probe;
      if (!probe.init_server_mtls(cert_pem, key_pem, trusted_client_ca_pem)) {
        LOG_ERROR("mTLS TCP: invalid certificate/key/trust preflight, listener disabled.");
        return;
      }
    }
    if (!wsa_init.ok) {
      LOG_ERROR("TLS TCP: Winsock not initialized.");
      return;
    }
    // Bad worker configuration is an invalid listener configuration: reject
    // before bind/listen, not in the small window after opening the port.
    const int max_workers = (std::min)(32, state_->max_connections);
    if (max_workers <= 0) {
      LOG_ERROR("mTLS TCP: refusing nonpositive client worker budget.");
      return;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
      LOG_ERROR("TLS TCP: socket() failed");
      return;
    }

    // WinSock SO_REUSEADDR permits competing binds on Windows. Do not
    // permit another process to share/hijack an mTLS listener, especially
    // for explicit non-loopback binds. Fail closed when unsupported (Wine
    // compatibility and restart behavior require separate native tests).
    int exclusive = 1;
    if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   (const char*)&exclusive, sizeof(exclusive)) == SOCKET_ERROR) {
      LOG_ERROR("mTLS TCP: cannot reserve exclusive listener address.");
      closesocket(s);
      return;
    }

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
      LOG_ERROR("TLS TCP: bind failed on port " + std::to_string(cfg.tls_port));
      closesocket(s);
      return;
    }
    if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
      LOG_ERROR("mTLS TCP: listen failed; refusing partially initialized service.");
      closesocket(s);
      return;
    }
    u_long mode = 1;
    if (ioctlsocket(s, FIONBIO, &mode) != 0) {
      LOG_ERROR("mTLS TCP: cannot enter bounded accept loop.");
      closesocket(s);
      return;
    }
    listen_socks_.push_back((uintptr_t)s);
    LOG_INFO("TLS TCP server listening on port " + std::to_string(cfg.tls_port));

    // Admission has two independent budgets: at most four unauthenticated
    // handshakes and at most max_connections total TLS client workers. A
    // slow-drip peer cannot indefinitely hold the single accept thread.
    //
    // The accept loop owns cancellation but NEVER closes a worker socket.
    // shutdown() interrupts pending socket I/O; its worker closes exactly
    // once after TLS cleanup. A completed handshake is removed from the
    // cancellation set BEFORE the authenticated RPC handler is entered.
    struct PendingHandshake {
      SOCKET socket = INVALID_SOCKET;
      std::chrono::steady_clock::time_point deadline;
      bool completed = false;
      bool cancelled = false;
    };
    struct Admission {
      std::mutex mu;
      std::vector<std::shared_ptr<PendingHandshake>> pending;
      std::atomic<int> live_workers{0};
    };
    auto admission = std::make_shared<Admission>();
    constexpr std::size_t max_pending = 4;
    constexpr auto whole_handshake_budget = std::chrono::seconds(5);
    const auto role_policy =
        std::make_shared<const std::map<std::string, std::string>>(
            std::move(allowed_roles));

    const auto expire_pending = [admission]() {
      std::lock_guard<std::mutex> lk(admission->mu);
      const auto now = std::chrono::steady_clock::now();
      auto& slots = admission->pending;
      for (auto it = slots.begin(); it != slots.end();) {
        const auto& slot = *it;
        if (slot->completed) {
          it = slots.erase(it);
          continue;
        }
        if (!slot->cancelled && now >= slot->deadline) {
          slot->cancelled = true;
          // The worker alone owns closesocket. Closing from the watchdog
          // could race with success/promotion and WinSock descriptor reuse.
          (void)shutdown(slot->socket, SD_BOTH);
        }
        ++it;
      }
    };

    // The authenticated handler can be idle for up to 30 minutes; its
    // per-RPC policy checks alone cannot revoke a silent controller promptly.
    // The listener is already FIONBIO and polls at 50 ms when no client
    // connects. Observe the provisioned role file independently at most
    // every 250 ms even if no new connection or request arrives.
    constexpr auto policy_observation_period = std::chrono::milliseconds(250);
    auto next_policy_observation = std::chrono::steady_clock::now();
    if (state_->pilot_read_only && running->load())
      state_->daemon_state = wininspect::ServerState::State::Running;
    while (running->load()) {
      const auto now = std::chrono::steady_clock::now();
      if (now >= next_policy_observation) {
        next_policy_observation = now + policy_observation_period;
        if (!role_policy_freshness->current()) {
          // Serialize against final native input under the same generation
          // mutex. Do not fabricate a local Human input event or wildcard
          // release by principal; all TLS sessions still carry the sticky
          // policy denial latch.
          if (state_ && state_->control) {
            const bool revoked =
                state_->control->revoke_mtls_control_for_policy_change();
            if (revoked)
              LOG_WARN("mTLS TCP: policy drift revoked idle Agent/Script lease.");
          }
          LOG_WARN("mTLS TCP: role policy invalidated; stopping TLS accept loop.");
          break;
        }
      }
      expire_pending();
      SOCKET client = accept(s, nullptr, nullptr);
      if (client == INVALID_SOCKET) {
        Sleep(50);
        continue;
      }

      std::shared_ptr<PendingHandshake> pending;
      bool slot_granted = false;
      try {
        pending = std::make_shared<PendingHandshake>();
        pending->socket = client;
        pending->deadline =
            std::chrono::steady_clock::now() + whole_handshake_budget;
        std::lock_guard<std::mutex> lk(admission->mu);
        if (admission->pending.size() < max_pending &&
            admission->live_workers.load() < max_workers) {
          admission->pending.push_back(pending);
          admission->live_workers.fetch_add(1);
          slot_granted = true;
        }
      } catch (const std::exception&) {
        // Admission bookkeeping allocation must not leak the accepted
        // socket or crash the listener under memory pressure.
        closesocket(client);
        LOG_ERROR("mTLS TCP: unable to allocate preauthentication slot.");
        continue;
      }
      if (!slot_granted) {
        LOG_WARN("mTLS TCP: preauthentication/connection capacity exhausted.");
        closesocket(client);
        continue;
      }

      // Register the thread entry BEFORE starting it. If list allocation
      // throws, no std::thread exists; if the thread constructor throws,
      // erase the nonjoinable slot. Never let a joinable local thread
      // destruct during an allocation exception.
      try {
        std::lock_guard<std::mutex> tracking_lk(state_->thread_mu);
        state_->client_threads.emplace_back();
        auto& tracked = state_->client_threads.back();
        const auto done = tracked.done;
        try {
          tracked.t = std::thread(
            [this, client, pending, admission, role_policy,
             cert_pem, key_pem, trusted_client_ca_pem,
             read_only, admin_logs, no_clipboard, done,
             role_policy_freshness]() {
              // Destruction order matters: close admission under the same
              // watchdog mutex BEFORE the socket may be closed/reused.
              // Only after socket cleanup may the tracked thread report done.
              struct Finish {
                std::shared_ptr<Admission> admission;
                std::shared_ptr<std::atomic<bool>> done;
                ~Finish() noexcept {
                  admission->live_workers.fetch_sub(1);
                  done->store(true);
                }
              } finished{admission, done};
              SocketCustodian worker_socket(client);
              struct RetirePendingBeforeSocketClose {
                std::shared_ptr<Admission> admission;
                std::shared_ptr<PendingHandshake> pending;
                ~RetirePendingBeforeSocketClose() noexcept {
                  try {
                    std::lock_guard<std::mutex> lk(admission->mu);
                    pending->completed = true;
                  } catch (...) {
                    // A broken mutex is a fatal acceptance fault; do not let
                    // unwinding itself call std::terminate. The native fault
                    // gate must prove this ordinary path never throws.
                  }
                }
              } retire_pending{admission, pending};
              try {

              // Accepted sockets can inherit the listener's nonblocking
              // state. Timeout applies to individual OpenSSL I/O as a
              // secondary fail-safe; the accept loop enforces the ABSOLUTE
              // deadline independently even if the peer repeatedly drips.
              u_long blocking = 0;
              DWORD timeout_ms = 5000;
              bool configured =
                  ioctlsocket(client, FIONBIO, &blocking) == 0 &&
                  setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                             reinterpret_cast<const char*>(&timeout_ms),
                             sizeof(timeout_ms)) != SOCKET_ERROR &&
                  setsockopt(client, SOL_SOCKET, SO_SNDTIMEO,
                             reinterpret_cast<const char*>(&timeout_ms),
                             sizeof(timeout_ms)) != SOCKET_ERROR;

              auto tls = std::make_shared<wininspect::TlsSession>();
              std::string role;
              if (configured &&
                  tls->init_server_mtls(cert_pem, key_pem, trusted_client_ca_pem) &&
                  tls->handshake((uintptr_t)client) && tls->peer_authenticated()) {
                const auto it = role_policy->find(tls->peer_cert_sha256());
                if (it != role_policy->end())
                  role = it->second;
              }

              // Recheck policy after handshake before promoting a principal.
              const bool role_policy_current = role_policy_freshness->current();
              bool promote = false;
              {
                std::lock_guard<std::mutex> lk(admission->mu);
                // This lock is the linearization point between deadline
                // cancellation and authenticated connection promotion.
                promote = !pending->cancelled && !role.empty() &&
                    role_policy_current && !role_policy_freshness->revoked() &&
                    std::chrono::steady_clock::now() < pending->deadline;
                pending->completed = true;
              }
              if (!promote) {
                if (!role.empty())
                  LOG_WARN("mTLS TCP: authenticated handshake exceeded deadline.");
                return; // worker_socket closes this failed connection.
              }

              // Handshake-only receive/send budgets may not leak into the
              // authenticated session. The normal client handler installs
              // its own bounded receive-idle timeout.
              DWORD no_timeout = 0;
              if (setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                             reinterpret_cast<const char*>(&no_timeout),
                             sizeof(no_timeout)) == SOCKET_ERROR ||
                  setsockopt(client, SOL_SOCKET, SO_SNDTIMEO,
                             reinterpret_cast<const char*>(&no_timeout),
                             sizeof(no_timeout)) == SOCKET_ERROR) {
                return; // worker_socket closes this failed connection.
              }
              // Keepalive is a liveness optimization, not an auth decision.
              // Wine and some providers may not implement SIO_KEEPALIVE_VALS:
              // do not reject a verified session solely for that option.
              (void)set_tcp_keepalive(client);
              handle_socket_client(client, state_, backend_, "", read_only,
                                   admin_logs, no_clipboard,
                                   backend_->get_instance_identity(), 1800000,
                                   false, tls.get(), role, &worker_socket,
                                   role_policy_freshness);
              } catch (...) {
                // A running std::thread may not propagate exceptions: that
                // would terminate the whole daemon. Before handoff the worker
                // owns the socket; after handoff the handler owns cleanup.
                try { LOG_ERROR("mTLS TCP: guarded client worker failed."); }
                catch (...) {} // Logging must not trigger std::terminate.
              }
            });
        } catch (const std::exception&) {
          state_->client_threads.pop_back(); // No joinable thread.
          throw;
        }
      } catch (const std::exception&) {
        // A worker allocation/start failure must not leak an accepted
        // socket or admission capacity. Do not continue with a detached
        // or untracked TLS worker.
        {
          std::lock_guard<std::mutex> lk(admission->mu);
          pending->cancelled = true;
          pending->completed = true;
        }
        (void)shutdown(client, SD_BOTH);
        closesocket(client);
        admission->live_workers.fetch_sub(1);
        LOG_ERROR("mTLS TCP: unable to start bounded handshake worker.");
      }
    }
    // Shutdown applies to pending unauthenticated connections only. The
    // established client handlers have already left the pending set and
    // retain the daemon's existing thread/lease cleanup responsibility.
    {
      std::lock_guard<std::mutex> lk(admission->mu);
      for (const auto& slot : admission->pending) {
        if (!slot->completed && !slot->cancelled) {
          slot->cancelled = true;
          (void)shutdown(slot->socket, SD_BOTH);
        }
      }
    }
  }

  void TcpServer::start(std::atomic<bool>* running, const wininspect::NetworkConfig& cfg,
                        const std::string& auth_keys, bool read_only, bool admin_logs,
                        bool no_clipboard, bool allow_unauthenticated_nonloopback)
  {
    if (!wsa_init.ok) {
      LOG_ERROR("TCP Server: Winsock not initialized.");
      return;
    }

    if (cfg.bind.empty()) {
      LOG_ERROR("TCP Server: No bind addresses configured.");
      return;
    }

    std::string port_str = std::to_string(cfg.port);
    std::vector<SOCKET> socks;

    for (auto& ba : cfg.bind) {
      if (auth_keys.empty() && !is_loopback_bind_address(ba.address)) {
        if (!is_unauthenticated_tcp_bind_allowed(ba.address, allow_unauthenticated_nonloopback)) {
          LOG_ERROR("TCP Server: refusing unauthenticated non-loopback bind on " + ba.address);
          continue;
        }
        LOG_WARN("TCP Server: unauthenticated non-loopback bind explicitly allowed on " + ba.address);
      }

      struct addrinfo hints = {};
      hints.ai_family = ba.family;
      hints.ai_socktype = SOCK_STREAM;
      hints.ai_protocol = IPPROTO_TCP;
      hints.ai_flags = AI_PASSIVE;

      struct addrinfo* result = nullptr;
      int rc = getaddrinfo(ba.address.c_str(), port_str.c_str(), &hints, &result);
      if (rc != 0) {
        LOG_WARN("TCP Server: getaddrinfo failed for " + ba.address + ": " + std::to_string(rc));
        continue;
      }

      for (auto* rp = result; rp; rp = rp->ai_next) {
        SOCKET s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == INVALID_SOCKET) {
          LOG_WARN("TCP Server: socket() failed for " + ba.address + ": " +
                   std::to_string(WSAGetLastError()));
          continue;
        }

        // Dual-stack: disable IPV6_V6ONLY so AF_INET6 handles both v4 and v6
        if (rp->ai_family == AF_INET6 && ba.family == AF_UNSPEC) {
          int off = 0;
          setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&off, sizeof(off));
        }

        // Enable address reuse for quick restarts
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on));

        if (bind(s, rp->ai_addr, (int)rp->ai_addrlen) == SOCKET_ERROR) {
          LOG_ERROR("TCP Server: bind failed on " + ba.address + ":" + port_str + " — " +
                    std::to_string(WSAGetLastError()));
          closesocket(s);
          continue;
        }

        if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
          LOG_ERROR("TCP Server: listen failed on " + ba.address + ": " +
                    std::to_string(WSAGetLastError()));
          closesocket(s);
          continue;
        }

        // Get the actual bound address for logging
        struct sockaddr_storage bound_addr;
        socklen_t bound_len = sizeof(bound_addr);
        char addr_str[64] = {};
        if (getsockname(s, (struct sockaddr*)&bound_addr, &bound_len) == 0) {
          if (bound_addr.ss_family == AF_INET) {
            auto* sin = (struct sockaddr_in*)&bound_addr;
            inet_ntop(AF_INET, &sin->sin_addr, addr_str, sizeof(addr_str));
          }
          else if (bound_addr.ss_family == AF_INET6) {
            auto* sin6 = (struct sockaddr_in6*)&bound_addr;
            inet_ntop(AF_INET6, &sin6->sin6_addr, addr_str, sizeof(addr_str));
          }
        }

        LOG_INFO("TCP Server listening on [" + std::string(addr_str) + "]:" + port_str);
        socks.push_back(s);
      }
      freeaddrinfo(result);
    }

    if (socks.empty()) {
      LOG_ERROR("TCP Server: No sockets could be bound.");
      return;
    }

    // Store for stop()
    for (auto s : socks)
      listen_socks_.push_back((uintptr_t)s);

    // Accept loop — use select() on all listening sockets
    fd_set read_fds;
    while (running->load()) {
      FD_ZERO(&read_fds);
      SOCKET max_fd = 0;
      for (auto s : socks) {
        FD_SET(s, &read_fds);
        if (s > max_fd)
          max_fd = s;
      }

      struct timeval tv = {0, 100000}; // 100ms timeout
      int sel_rc = select((int)max_fd + 1, &read_fds, nullptr, nullptr, &tv);
      if (sel_rc == SOCKET_ERROR)
        break;
      if (sel_rc == 0)
        continue; // timeout, loop

      for (auto s : socks) {
        if (!FD_ISSET(s, &read_fds))
          continue;

        SOCKET client = accept(s, nullptr, nullptr);
        if (client == INVALID_SOCKET)
          continue;

        set_tcp_keepalive(client);

        u_long mode = 0;
        ioctlsocket(client, FIONBIO, &mode);

        // Rate limiting
        if (cfg.rate_limit_ms > 0) {
          auto now = std::chrono::steady_clock::now();
          auto elapsed =
              std::chrono::duration_cast<std::chrono::milliseconds>(now - state_->last_accept_time)
                  .count();
          if (elapsed < cfg.rate_limit_ms) {
            closesocket(client);
            continue;
          }
          state_->last_accept_time = now;
        }

        {
          std::lock_guard<std::mutex> lk(state_->thread_mu);
          ThreadHandle th;
          th.t = std::thread([this, client, auth_keys, read_only, admin_logs, no_clipboard,
                              done = th.done, cfg]() {
            handle_socket_client(client, state_, backend_, auth_keys, read_only, admin_logs,
                                 no_clipboard, backend_->get_instance_identity(),
                                 cfg.tcp_idle_timeout_ms);
            *done = true;
          });
          state_->client_threads.push_back(std::move(th));
        }
      }
    }

    for (auto s : socks)
      closesocket(s);
    listen_socks_.clear();
  }

} // namespace wininspectd
#endif
