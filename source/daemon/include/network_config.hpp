#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/network_config.hpp"
#include <optional>

namespace wininspectd {

  /// True only for addresses that are explicitly local to this host.
  /// Unknown hostnames and wildcard/non-loopback addresses fail closed.
  bool is_loopback_bind_address(const std::string& address);
  /// Whether unauthenticated TCP may bind this address under the explicit policy.
  bool is_unauthenticated_tcp_bind_allowed(const std::string& address,
                                           bool allow_nonloopback);

  /// Current mTLS TCP listener supports one explicit IPv4 bind address.
  /// Choose it from the shared NetworkConfig rather than binding INADDR_ANY.
  /// Returns nullopt on missing, ambiguous, malformed or IPv6-only settings;
  /// never widens a loopback bind to a wildcard.
  std::optional<std::string> select_mtls_ipv4_bind(const wininspect::NetworkConfig& cfg);

  /// Parse CLI flags and merge them over a loaded NetworkConfig.
  /// Flags that are not set leave the config value unchanged (from file).
  /// Flags that are set override the config value.
  ///
  /// Supports:
  ///   --bind <address>        (can be specified multiple times)
  ///   --ipv4                  (pin to IPv4 only, overrides bind family)
  ///   --ipv6                  (pin to IPv6 only, overrides bind family)
  ///   --port <n>              (TCP port)
  ///   --discovery-port <n>    (UDP discovery port)
  ///   --instance-name <s>     (override identity name in config)
  ///   --rendezvous <url>      (add rendezvous endpoint)
  ///   --rendezvous-key <key>  (set rendezvous crypto key)
  ///   --config <path>         (config file path)
  ///   --no-config             (don't read/write config)
  ///   --include-hostname     (existing flag)
  ///   --rate-limit-ms <n>
  ///   --request-timeout <n>
  wininspect::NetworkConfig apply_cli_overrides(const wininspect::NetworkConfig& base, int argc,
                                                char** argv);

} // namespace wininspectd
