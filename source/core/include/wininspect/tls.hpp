#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <memory>
#include <string>
#include <vector>
#include <cstdint>
#include "io_deadline.hpp"

#ifdef _WIN32
#include <winsock2.h>
#endif

namespace wininspect {

  /// TLS 1.3 session wrapper using OpenSSL.
  ///
  /// Provides encrypted send/recv over an already-connected socket.
  /// When compiled without WININSPECT_HAVE_OPENSSL, all methods return
  /// false and log errors — the caller should fall back gracefully.
  class TlsSession
  {
  public:
    TlsSession();
    ~TlsSession();

    /// Initialize as server-side TLS with certificate and private key in PEM.
    [[nodiscard]] bool init_server(const std::string& cert_pem, const std::string& key_pem);

    /// Legacy TLS (no authenticated client identity). NOT usable for
    /// desktop control or secure remote administration.
    [[nodiscard]] bool init_client();

    /// Mutually authenticated TLS 1.3. Inputs are injected PEM material from
    /// a bounded, ephemeral secret provider; NEVER write private keys into
    /// source control or log them. Empty/malformed trust or identity fails.
    /// Identity PEM is leaf first, followed by its ordered intermediates
    /// (at most eight certs / 1 MiB). Intermediates are delivered to peers,
    /// never installed as trust anchors. mTLS leafs require explicit role EKU
    /// and digitalSignature KeyUsage; CA identities are rejected.
    [[nodiscard]] bool init_server_mtls(const std::string& server_cert_pem,
                                        const std::string& server_key_pem,
                                        const std::string& trusted_client_ca_pem);
    [[nodiscard]] bool init_client_mtls(const std::string& client_cert_pem,
                                        const std::string& client_key_pem,
                                        const std::string& trusted_server_ca_pem,
                                        const std::string& expected_server_dns);

    /// True only when mTLS peer chain + expected name (for clients) was
    /// verified. A successful ordinary TLS session is NOT authenticated.
    [[nodiscard]] bool peer_authenticated() const;
    /// Canonical lowercase SHA256 digest of verified peer's DER certificate.
    /// Empty unless peer_authenticated(); use with connection-scoped nonce.
    [[nodiscard]] std::string peer_cert_sha256() const;

    /// Perform at most one TLS handshake attempt on an already-connected,
    /// caller-owned socket. Failed setup, socket attachment or peer verification
    /// consumes this session; create a new TlsSession to retry. This wrapper
    /// borrows the socket and never closes the caller's descriptor.
    [[nodiscard]] bool handshake(uintptr_t socket);

    // Opt-in borrowed nonblocking socket; one absolute deadline per phase.
    // Existing blocking callers are unchanged. A failed I/O phase is terminal.
    [[nodiscard]] bool set_io_deadline(uintptr_t socket, IoDeadline deadline);

    /// Send encrypted data. Returns true if all bytes were sent.
    [[nodiscard]] bool send(uintptr_t socket, const std::vector<uint8_t>& data);

    /// Receive decrypted data. Returns true if data was read.
    [[nodiscard]] bool recv(uintptr_t socket, std::vector<uint8_t>& data);

    /// Read exactly len decrypted bytes into the caller's destination.
    /// Unlike recv(vector), this preserves subsequent bytes within the TLS
    /// stream for the next length-prefixed RPC read. Returns false on EOF,
    /// handshake absence, invalid destination, or a short/failed read.
    [[nodiscard]] bool recv_exact(uintptr_t socket, void* dest, std::uint32_t len);

    /// True after a successful handshake.
    [[nodiscard]] bool is_initialized() const;

    /// Generate a self-signed EC (P-256) certificate and key in PEM format.
    /// Useful for LAN deployments where a CA-signed cert is not available.
    [[nodiscard]] static bool generate_self_signed_cert(const std::string& subject,
                                                        std::string& out_cert_pem,
                                                        std::string& out_key_pem);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
  };

} // namespace wininspect
