#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <atomic>
#include <functional>
#include <string>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "server_state.hpp"
#include "wininspect/network_config.hpp"

namespace wininspect {
  class IBackend;
} // namespace wininspect

namespace wininspectd {

  class TcpServer
  {
  public:
    TcpServer(wininspect::ServerState* state, wininspect::IBackend* backend);
    ~TcpServer();

    void start(std::atomic<bool>* running, const wininspect::NetworkConfig& cfg,
               const std::string& auth_keys = "", bool read_only = false, bool admin_logs = false,
               bool no_clipboard = false, bool allow_unauthenticated_nonloopback = false);

    /// mTLS-only TCP listener on cfg.tls_port. Requires an explicit,
    /// nonempty client CA trust bundle and verified peer certificate.
    /// Unlike legacy plaintext TCP, SSH signature identity is not accepted
    /// as a substitute for client certificate authentication here.
    void start_tls(std::atomic<bool>* running, const wininspect::NetworkConfig& cfg,
                   const std::string& cert_pem, const std::string& key_pem,
                   const std::string& trusted_client_ca_pem,
                   const std::string& client_role_allowlist,
                   const std::string& client_role_allowlist_path,
                   bool read_only = false, bool admin_logs = false,
                   bool no_clipboard = false);
    void stop();

  private:
    wininspect::ServerState* state_;
    wininspect::IBackend* backend_;
    std::vector<uintptr_t> listen_socks_;
  };

} // namespace wininspectd
