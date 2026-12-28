// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/tls.hpp"
#include "wininspect/logger.hpp"

#ifdef WININSPECT_HAVE_OPENSSL
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/evp.h>
#include <openssl/ec.h>
#include <openssl/rand.h>
#include "wininspect/tls_io_phase.hpp"
#endif

#include <cstring>
#include <algorithm>
#include <array>
#include <set>
#include <utility>
#include <optional>

namespace wininspect {

#ifdef WININSPECT_HAVE_OPENSSL

  // ── OpenSSL one-time init ───────────────────────────────────────────────────

  namespace {
    struct SslInit
    {
      SslInit()
      {
        SSL_load_error_strings();
        OpenSSL_add_ssl_algorithms();
      }
    };
    static SslInit s_ssl_init;
  } // namespace

  // ── Impl ────────────────────────────────────────────────────────────────────

  struct TlsSession::Impl
  {
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    bool is_server = false;
    bool handshake_done = false;
    bool handshake_attempted = false;
    bool require_verified_peer = false;
    std::string expected_server_dns;
    std::string verified_peer_digest;
    std::optional<IoDeadline> deadline;
    std::optional<uintptr_t> deadline_socket;
  };

  bool TlsSession::set_io_deadline(uintptr_t socket, IoDeadline deadline)
  {
    if (deadline <= IoClock::now() ||
        (impl_->deadline_socket && *impl_->deadline_socket != socket) ||
        (impl_->handshake_attempted && !impl_->handshake_done)) return false;
    if (!impl_->deadline_socket) {
      // Bounded mode must be selected before handshake; no midstream change
      // of the borrowed socket's blocking policy.
      if (impl_->handshake_attempted || !io_nonblocking(static_cast<IoSocket>(socket))) return false;
      impl_->deadline_socket = socket;
    }
    impl_->deadline = deadline;
    return true;
  }

  TlsSession::TlsSession() : impl_(new Impl) {}

  TlsSession::~TlsSession()
  {
    if (impl_->ssl)
      SSL_free(impl_->ssl);
    if (impl_->ctx)
      SSL_CTX_free(impl_->ctx);
  }

  bool TlsSession::is_initialized() const
  {
    return impl_->handshake_done;
  }

  // ── Self-signed cert generation (EC P-256) ──────────────────────────────────

  bool TlsSession::generate_self_signed_cert(const std::string& subject, std::string& out_cert_pem,
                                             std::string& out_key_pem)
  {
    // EVP key generation avoids OpenSSL 3's deprecated EC_KEY APIs.
    // The keygen context is consumed only here; the EVP_PKEY is released below.
    EVP_PKEY_CTX* key_ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
    if (!key_ctx)
      return false;
    EVP_PKEY* pkey = nullptr;
    const bool key_ok = EVP_PKEY_keygen_init(key_ctx) > 0 &&
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(key_ctx, NID_X9_62_prime256v1) > 0 &&
        EVP_PKEY_keygen(key_ctx, &pkey) > 0 && pkey != nullptr;
    EVP_PKEY_CTX_free(key_ctx);
    if (!key_ok) {
      EVP_PKEY_free(pkey);
      return false;
    }

    // Create self-signed X.509 certificate
    X509* x509 = X509_new();
    if (!x509) {
      EVP_PKEY_free(pkey);
      return false;
    }

    ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
    X509_gmtime_adj(X509_get_notBefore(x509), 0);
    X509_gmtime_adj(X509_get_notAfter(x509), 365 * 24 * 3600); // 1 year

    // OpenSSL 4.x const-corrected X509_get_subject_name return type
    auto* name = const_cast<X509_NAME*>(X509_get_subject_name(x509));
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)subject.c_str(), -1,
                               -1, 0);
    X509_set_issuer_name(x509, name);
    X509_set_pubkey(x509, pkey);
    X509_sign(x509, pkey, EVP_sha256());

    // Write cert PEM
    BIO* bio = BIO_new(BIO_s_mem());
    if (!PEM_write_bio_X509(bio, x509)) {
      BIO_free(bio);
      X509_free(x509);
      EVP_PKEY_free(pkey);
      return false;
    }
    char* cert_data = nullptr;
    long cert_len = BIO_get_mem_data(bio, &cert_data);
    out_cert_pem.assign(cert_data, cert_len);
    BIO_free(bio);

    // Write key PEM
    bio = BIO_new(BIO_s_mem());
    if (!PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr)) {
      BIO_free(bio);
      X509_free(x509);
      EVP_PKEY_free(pkey);
      return false;
    }
    char* key_data = nullptr;
    long key_len = BIO_get_mem_data(bio, &key_data);
    out_key_pem.assign(key_data, key_len);
    BIO_free(bio);

    X509_free(x509);
    EVP_PKEY_free(pkey);
    return true;
  }

  // Strictly accept a sequence of CERTIFICATE PEM blocks separated only
  // by ASCII whitespace. PEM_read_bio_X509() alone cannot distinguish EOF
  // from malformed trailing PEM because both may return null.
  static std::size_t count_strict_ca_blocks(const std::string& pem)
  {
    static const std::string begin = "-----BEGIN CERTIFICATE-----";
    static const std::string end = "-----END CERTIFICATE-----";
    const auto whitespace = [](char c) {
      return c == ' ' || c == '\n' || c == '\r' || c == '\t';
    };
    const auto base64 = [](char c) {
      return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
             (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
    };
    std::size_t cursor = 0;
    std::size_t count = 0;
    while (cursor < pem.size()) {
      while (cursor < pem.size() && whitespace(pem[cursor]))
        ++cursor;
      if (cursor == pem.size())
        break;
      if (pem.compare(cursor, begin.size(), begin) != 0)
        return 0;
      cursor += begin.size();
      std::size_t encoded = 0;
      while (cursor < pem.size() &&
             pem.compare(cursor, end.size(), end) != 0) {
        const char next = pem[cursor++];
        if (base64(next))
          ++encoded;
        else if (!whitespace(next))
          return 0;
      }
      if (encoded == 0 || cursor >= pem.size())
        return 0;
      cursor += end.size();
      if (++count > 32)
        return 0;
    }
    return count;
  }

  // Trust must be explicitly supplied by a disposable secret mount; never
  // inherit a machine-global certificate store for remote control identity.
  static bool install_trust_bundle(SSL_CTX* ctx, const std::string& ca_pem)
  {
    if (!ctx || ca_pem.empty() || ca_pem.size() > 1024 * 1024)
      return false;
    const auto expected = count_strict_ca_blocks(ca_pem);
    if (expected == 0)
      return false;
    X509_STORE* store = SSL_CTX_get_cert_store(ctx); // SSL_CTX owns the store.
    bool ok = store != nullptr;
    std::set<std::array<unsigned char, 32>> fingerprints;
    std::size_t offset = 0;
    constexpr char footer[] = "-----END CERTIFICATE-----";
    for (std::size_t i = 0; i < expected && ok; ++i) {
      // Decode each validated block from its header. Whitespace separators
      // can include indentation on the same line as the next PEM header.
      const auto start = ca_pem.find_first_not_of(" \t\r\n", offset);
      if (start == std::string::npos)
        return false;
      const auto end = ca_pem.find(footer, start);
      if (end == std::string::npos)
        return false;
      offset = end + sizeof(footer) - 1;
      BIO* bio = BIO_new_mem_buf(ca_pem.data() + start, static_cast<int>(offset - start));
      if (!bio)
        return false;
      X509* certificate = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
      BIO_free(bio);
      if (!certificate) {
        ok = false; // Malformed or truncated exact-count X.509 bundle.
        break;
      }
      unsigned char digest[EVP_MAX_MD_SIZE] = {};
      unsigned int digest_size = 0;
      // Explicit v3 basicConstraints CA:TRUE is required. Legacy implicit
      // v1 CA heuristics (OpenSSL check_ca values 3,4,5) are not sufficient.
      ok = X509_check_ca(certificate) == 1 &&
           X509_digest(certificate, EVP_sha256(), digest, &digest_size) == 1 &&
           digest_size == 32;
      if (ok) {
        std::array<unsigned char, 32> fingerprint{};
        std::copy_n(digest, 32, fingerprint.begin());
        ok = fingerprints.emplace(fingerprint).second;
      }
      if (ok)
        ok = X509_STORE_add_cert(store, certificate) == 1;
      X509_free(certificate);
    }
    return ok && fingerprints.size() == expected;
  }

  static bool load_tls_identity(SSL_CTX* ctx, const std::string& cert_pem,
                                const std::string& key_pem, int leaf_purpose)
  {
    if (!ctx || cert_pem.empty() || key_pem.empty() ||
        cert_pem.size() > 1024 * 1024 || key_pem.size() > 1024 * 1024 ||
        (leaf_purpose != X509_PURPOSE_SSL_SERVER && leaf_purpose != X509_PURPOSE_SSL_CLIENT))
      return false;
    // Identity chains are untrusted delivery material, not trust anchors.
    // Require leaf-first, contiguous PEM blocks so malformed suffixes cannot
    // silently turn a supplied chain into a leaf-only identity.
    std::vector<std::unique_ptr<X509, decltype(&X509_free)>> chain;
    size_t position = 0;
    constexpr char begin[] = "-----BEGIN CERTIFICATE-----";
    constexpr char end[] = "-----END CERTIFICATE-----";
    while (position < cert_pem.size()) {
      position = cert_pem.find_first_not_of(" \t\r\n", position);
      if (position == std::string::npos)
        break;
      if (chain.size() == 8 || cert_pem.compare(position, sizeof(begin) - 1, begin) != 0)
        return false;
      const size_t finish = cert_pem.find(end, position + sizeof(begin) - 1);
      if (finish == std::string::npos)
        return false;
      const size_t length = finish + sizeof(end) - 1 - position;
      BIO* cb = BIO_new_mem_buf(cert_pem.data() + position, static_cast<int>(length));
      if (!cb)
        return false;
      X509* certificate = PEM_read_bio_X509(cb, nullptr, nullptr, nullptr);
      BIO_free(cb);
      if (!certificate)
        return false;
      std::unique_ptr<X509, decltype(&X509_free)> owned(certificate, &X509_free);
      for (const auto& previous : chain) {
        if (X509_cmp(previous.get(), certificate) == 0)
          return false;
      }
      if (!chain.empty()) {
        // The next block must actually issue the preceding certificate.
        // Signature/order checks do not add it to the verification store.
        if (X509_check_ca(certificate) != 1 ||
            X509_check_issued(certificate, chain.back().get()) != X509_V_OK)
          return false;
        EVP_PKEY* issuer_key = X509_get_pubkey(certificate);
        const bool signature_ok = issuer_key &&
            X509_verify(chain.back().get(), issuer_key) == 1;
        EVP_PKEY_free(issuer_key);
        if (!signature_ok)
          return false;
      }
      chain.push_back(std::move(owned));
      position += length;
    }
    if (chain.empty())
      return false;
    X509* leaf = chain.front().get();
    // mTLS identities must be signing end-entities with an explicit EKU for
    // their role. Legacy unauthenticated TLS keeps its separate leaf policy.
    const auto flags = X509_get_extension_flags(leaf);
    const auto usage = X509_get_key_usage(leaf);
    const auto extended = X509_get_extended_key_usage(leaf);
    const auto required_eku = leaf_purpose == X509_PURPOSE_SSL_SERVER ?
        XKU_SSL_SERVER : XKU_SSL_CLIENT;
    if (X509_check_ca(leaf) != 0 || X509_check_purpose(leaf, leaf_purpose, 0) != 1 ||
        (flags & EXFLAG_KUSAGE) == 0 || (usage & KU_DIGITAL_SIGNATURE) == 0 ||
        (flags & EXFLAG_XKUSAGE) == 0 || (extended & required_eku) == 0)
      return false;
    BIO* kb = BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size()));
    if (!kb)
      return false;
    // Unattended configuration must never prompt for an encrypted key.
    EVP_PKEY* private_key = PEM_read_bio_PrivateKey(
        kb, nullptr, [](char*, int, int, void*) { return 0; }, nullptr);
    BIO_free(kb);
    bool ok = private_key &&
        SSL_CTX_use_certificate(ctx, leaf) == 1 &&
        SSL_CTX_use_PrivateKey(ctx, private_key) == 1 &&
        SSL_CTX_check_private_key(ctx) == 1 &&
        SSL_CTX_clear_chain_certs(ctx) == 1;
    for (size_t i = 1; ok && i < chain.size(); ++i) {
      // add1 retains its own reference; the local vector still owns these.
      ok = SSL_CTX_add1_chain_cert(ctx, chain[i].get()) == 1;
    }
    EVP_PKEY_free(private_key);
    return ok;
  }

  bool TlsSession::init_server_mtls(const std::string& server_cert_pem,
                                    const std::string& server_key_pem,
                                    const std::string& trusted_client_ca_pem)
  {
    // Validate limits BEFORE any legacy PEM parsing or socket publication.
    // The legacy init_server() uses a default password callback; an encrypted
    // private key could otherwise prompt an unattended daemon operator.
    if (impl_->ctx || server_cert_pem.empty() || server_key_pem.empty() ||
        trusted_client_ca_pem.empty() ||
        server_cert_pem.size() > 1024 * 1024 ||
        server_key_pem.size() > 1024 * 1024 ||
        trusted_client_ca_pem.size() > 1024 * 1024)
      return false;
    impl_->ctx = SSL_CTX_new(TLS_server_method());
    if (!impl_->ctx)
      return false;
    const bool configured =
        SSL_CTX_set_min_proto_version(impl_->ctx, TLS1_3_VERSION) == 1 &&
        SSL_CTX_set_max_proto_version(impl_->ctx, TLS1_3_VERSION) == 1 &&
        // Strict mTLS identity parser performs one no-prompt key load only.
        load_tls_identity(impl_->ctx, server_cert_pem, server_key_pem,
                          X509_PURPOSE_SSL_SERVER) &&
        install_trust_bundle(impl_->ctx, trusted_client_ca_pem);
    if (!configured) {
      SSL_CTX_free(impl_->ctx);
      impl_->ctx = nullptr;
      return false;
    }
    SSL_CTX_set_verify(impl_->ctx,
                       SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                       nullptr);
    SSL_CTX_set_verify_depth(impl_->ctx, 3);
    SSL_CTX_set_session_cache_mode(impl_->ctx, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_num_tickets(impl_->ctx, 0);
    impl_->is_server = true;
    impl_->require_verified_peer = true;
    return true;
  }

  bool TlsSession::init_client_mtls(const std::string& client_cert_pem,
                                    const std::string& client_key_pem,
                                    const std::string& trusted_server_ca_pem,
                                    const std::string& expected_server_dns)
  {
    // Keep server/client mTLS pre-parse limits symmetric. Refuse empty or
    // oversized identity/trust inputs before constructing a TLS context or
    // parsing any private key; one invalid field must not consume resources
    // while an earlier field is being parsed.
    // OpenSSL's SSL_set1_host consumes a NUL-terminated C string: reject
    // embedded NUL instead of checking only a caller-supplied name prefix.
    if (impl_->ctx || client_cert_pem.empty() || client_key_pem.empty() ||
        trusted_server_ca_pem.empty() ||
        client_cert_pem.size() > 1024 * 1024 ||
        client_key_pem.size() > 1024 * 1024 ||
        trusted_server_ca_pem.size() > 1024 * 1024 ||
        expected_server_dns.empty() || expected_server_dns.size() > 253 ||
        expected_server_dns.find('\0') != std::string::npos)
      return false;
    impl_->ctx = SSL_CTX_new(TLS_client_method());
    if (!impl_->ctx)
      return false;
    const bool configured =
        SSL_CTX_set_min_proto_version(impl_->ctx, TLS1_3_VERSION) == 1 &&
        SSL_CTX_set_max_proto_version(impl_->ctx, TLS1_3_VERSION) == 1 &&
        load_tls_identity(impl_->ctx, client_cert_pem, client_key_pem,
                            X509_PURPOSE_SSL_CLIENT) &&
        install_trust_bundle(impl_->ctx, trusted_server_ca_pem);
    if (!configured) {
      SSL_CTX_free(impl_->ctx);
      impl_->ctx = nullptr;
      return false;
    }
    SSL_CTX_set_verify(impl_->ctx, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_verify_depth(impl_->ctx, 3);
    SSL_CTX_set_session_cache_mode(impl_->ctx, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_num_tickets(impl_->ctx, 0);
    impl_->expected_server_dns = expected_server_dns;
    impl_->require_verified_peer = true;
    return true;
  }

  bool TlsSession::peer_authenticated() const
  {
    if (!impl_->handshake_done || !impl_->require_verified_peer ||
        impl_->verified_peer_digest.empty() || !impl_->ssl ||
        SSL_get_verify_result(impl_->ssl) != X509_V_OK)
      return false;
    // Verification at handshake is not permanent authority. A long-lived
    // mTLS connection must stop admitting control as soon as its leaf
    // certificate is no longer within its X.509 validity interval.
    X509* peer = SSL_get1_peer_certificate(impl_->ssl);
    if (!peer)
      return false;
    const bool valid_dates =
        X509_cmp_current_time(X509_get0_notBefore(peer)) < 0 &&
        X509_cmp_current_time(X509_get0_notAfter(peer)) > 0;
    X509_free(peer);
    return valid_dates;
  }

  std::string TlsSession::peer_cert_sha256() const
  {
    return peer_authenticated() ? impl_->verified_peer_digest : std::string{};
  }

  // ── Server init ─────────────────────────────────────────────────────────────

  bool TlsSession::init_server(const std::string& cert_pem, const std::string& key_pem)
  {
    if (impl_->ctx)
      return false;
    impl_->ctx = SSL_CTX_new(TLS_server_method());
    if (!impl_->ctx) {
      LOG_ERROR("TLS: SSL_CTX_new(TLS_server_method) failed");
      return false;
    }

    SSL_CTX_set_min_proto_version(impl_->ctx, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(impl_->ctx, TLS1_3_VERSION);

    // Load certificate from PEM string
    BIO* bio = BIO_new_mem_buf(cert_pem.data(), (int)cert_pem.size());
    X509* cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!cert) {
      LOG_ERROR("TLS: failed to parse certificate PEM");
      SSL_CTX_free(impl_->ctx);
      impl_->ctx = nullptr;
      return false;
    }

    // Load private key from PEM string
    bio = BIO_new_mem_buf(key_pem.data(), (int)key_pem.size());
    EVP_PKEY* key = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!key) {
      LOG_ERROR("TLS: failed to parse private key PEM");
      X509_free(cert);
      SSL_CTX_free(impl_->ctx);
      impl_->ctx = nullptr;
      return false;
    }

    if (SSL_CTX_use_certificate(impl_->ctx, cert) != 1) {
      LOG_ERROR("TLS: SSL_CTX_use_certificate failed");
      X509_free(cert);
      EVP_PKEY_free(key);
      SSL_CTX_free(impl_->ctx);
      impl_->ctx = nullptr;
      return false;
    }
    if (SSL_CTX_use_PrivateKey(impl_->ctx, key) != 1) {
      LOG_ERROR("TLS: SSL_CTX_use_PrivateKey failed");
      X509_free(cert);
      EVP_PKEY_free(key);
      SSL_CTX_free(impl_->ctx);
      impl_->ctx = nullptr;
      return false;
    }

    X509_free(cert);
    EVP_PKEY_free(key);
    impl_->is_server = true;
    return true;
  }

  // ── Client init ─────────────────────────────────────────────────────────────

  bool TlsSession::init_client()
  {
    if (impl_->ctx)
      return false;
    impl_->ctx = SSL_CTX_new(TLS_client_method());
    if (!impl_->ctx) {
      LOG_ERROR("TLS: SSL_CTX_new(TLS_client_method) failed");
      return false;
    }

    SSL_CTX_set_min_proto_version(impl_->ctx, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(impl_->ctx, TLS1_3_VERSION);
    // Accept self-signed certs (LAN deployment scenario)
    SSL_CTX_set_verify(impl_->ctx, SSL_VERIFY_NONE, nullptr);
    return true;
  }

  // ── Handshake ───────────────────────────────────────────────────────────────

  bool TlsSession::handshake(uintptr_t socket)
  {
    // One object owns at most one handshake attempt. Reuse must revoke the
    // prior identity even when the new socket is invalid; never leave stale
    // authenticated state or overwrite an owned SSL object.
    const bool attempted = impl_->handshake_attempted;
    impl_->handshake_attempted = true;
    impl_->handshake_done = false;
    impl_->verified_peer_digest.clear();
    if (impl_->ssl) {
      SSL_free(impl_->ssl);
      impl_->ssl = nullptr;
    }
    if (attempted) {
      LOG_ERROR("TLS: repeated handshake refused; create a new session");
      return false;
    }
    if (impl_->deadline_socket && *impl_->deadline_socket != socket) return false;
    if (!impl_->ctx) {
      LOG_ERROR("TLS: handshake called before init");
      return false;
    }

    // OpenSSL may return success from SSL_set_fd even for INVALID_SOCKET,
    // deferring the error until SSL_accept/SSL_connect. Reject the documented
    // invalid descriptor sentinel before allocating the SSL/BIO at all.
#ifdef _WIN32
    if (socket == static_cast<uintptr_t>(INVALID_SOCKET)) {
#else
    if (socket == static_cast<uintptr_t>(-1)) {
#endif
      LOG_ERROR("TLS: invalid supplied socket");
      return false;
    }

    impl_->ssl = SSL_new(impl_->ctx);
    if (!impl_->ssl) {
      LOG_ERROR("TLS: SSL_new failed");
      return false;
    }

    // A failed BIO/socket attachment is a failed first attempt. Do not
    // hand a half-attached SSL object to SSL_accept/SSL_connect or allow
    // reuse of this security principal after the failure.
    if (SSL_set_fd(impl_->ssl, (int)socket) != 1) {
      LOG_ERROR("TLS: failed to attach supplied socket");
      SSL_free(impl_->ssl);
      impl_->ssl = nullptr;
      return false;
    }
    if (impl_->require_verified_peer && !impl_->is_server) {
      // Check the presented server DNS-ID, not just its CA signature.
      if (SSL_set1_host(impl_->ssl, impl_->expected_server_dns.c_str()) != 1 ||
          SSL_set_tlsext_host_name(impl_->ssl,
                                  impl_->expected_server_dns.c_str()) != 1) {
        SSL_free(impl_->ssl);
        impl_->ssl = nullptr;
        return false;
      }
    }

    const int ret = ssl_phase(impl_->ssl, socket, impl_->deadline, [&] {
      return impl_->is_server ? SSL_accept(impl_->ssl) : SSL_connect(impl_->ssl);
    });
    if (ret != 1) {
      int err = impl_->deadline ? SSL_ERROR_SSL : SSL_get_error(impl_->ssl, ret);
      char err_buf[256];
      ERR_error_string_n(ERR_get_error(), err_buf, sizeof(err_buf));
      LOG_ERROR("TLS handshake failed (" + std::to_string(err) + "): " + err_buf);
      SSL_free(impl_->ssl);
      impl_->ssl = nullptr;
      return false;
    }

    if (impl_->require_verified_peer) {
      X509* peer = SSL_get1_peer_certificate(impl_->ssl);
      unsigned char digest[EVP_MAX_MD_SIZE] = {};
      unsigned int size = 0;
      const bool verified = peer && SSL_get_verify_result(impl_->ssl) == X509_V_OK &&
          X509_digest(peer, EVP_sha256(), digest, &size) == 1 && size == 32;
      X509_free(peer);
      if (!verified) {
        LOG_ERROR("mTLS: verified peer certificate required");
        SSL_free(impl_->ssl);
        impl_->ssl = nullptr;
        return false;
      }
      constexpr char hex[] = "0123456789abcdef";
      impl_->verified_peer_digest.resize(64);
      for (unsigned i = 0; i < 32; ++i) {
        impl_->verified_peer_digest[2 * i] = hex[digest[i] >> 4];
        impl_->verified_peer_digest[2 * i + 1] = hex[digest[i] & 0x0f];
      }
    }
    impl_->handshake_done = true;
    LOG_INFO("TLS 1.3 handshake complete (" + std::string(impl_->is_server ? "server" : "client") +
             ")");
    return true;
  }

  // ── Encrypted send/recv ─────────────────────────────────────────────────────

  bool TlsSession::send(uintptr_t socket, const std::vector<uint8_t>& data)
  {
    if (impl_->deadline_socket && *impl_->deadline_socket != socket) return false;
    if (!impl_->ssl || !impl_->handshake_done ||
        (impl_->require_verified_peer && !peer_authenticated()))
      return false;
    if (data.empty())
      return true;
    size_t sent = 0;
    while (sent < data.size()) {
      // An mTLS peer can expire during a multi-record response.
      if (impl_->require_verified_peer && !peer_authenticated())
        return false;
      // Do not assume the TLS provider writes an entire framed response in
      // one call. Bound a request and advance only by actual written bytes.
      const size_t remaining = data.size() - sent;
      const int request = static_cast<int>((std::min)(remaining, size_t{65536}));
      const int written = ssl_phase(impl_->ssl, socket, impl_->deadline, [&] {
        return SSL_write(impl_->ssl, data.data() + sent, request);
      });
      if (written <= 0) {
        if (impl_->deadline) { impl_->handshake_done = false; impl_->verified_peer_digest.clear(); }
        LOG_ERROR("TLS: SSL_write failed");
        return false;
      }
      sent += static_cast<size_t>(written);
    }
    return true;
  }

  bool TlsSession::recv(uintptr_t socket, std::vector<uint8_t>& data)
  {
    if (impl_->deadline_socket && *impl_->deadline_socket != socket) return false;
    if (!impl_->ssl || !impl_->handshake_done ||
        (impl_->require_verified_peer && !peer_authenticated()))
      return false;
    uint8_t buf[65536];
    const int n = ssl_phase(impl_->ssl, socket, impl_->deadline, [&] {
      return SSL_read(impl_->ssl, buf, sizeof(buf));
    });
    if (n <= 0) {
      if (impl_->deadline) { impl_->handshake_done = false; impl_->verified_peer_digest.clear(); }
      return false;
    }
    data.assign(buf, buf + n);
    return true;
  }
  bool TlsSession::recv_exact(uintptr_t socket, void* dest, std::uint32_t len)
  {
    if (impl_->deadline_socket && *impl_->deadline_socket != socket) return false;
    if (!impl_->ssl || !impl_->handshake_done ||
        (impl_->require_verified_peer && !peer_authenticated()) ||
        (len != 0 && dest == nullptr))
      return false;
    auto* out = static_cast<unsigned char*>(dest);
    std::uint32_t remaining = len;
    while (remaining > 0) {
      if (impl_->require_verified_peer && !peer_authenticated())
        return false; // Revalidate at every framed-read chunk.
      // SSL_read can return less than requested even on a blocking socket.
      // By requesting no more than remaining, OpenSSL retains trailing
      // decrypted data for the next framed RPC field rather than losing it.
      const int count = ssl_phase(impl_->ssl, socket, impl_->deadline, [&] {
        return SSL_read(impl_->ssl, out, static_cast<int>(
            (std::min)(remaining, static_cast<std::uint32_t>(65536))));
      });
      if (count <= 0) {
        if (impl_->deadline) { impl_->handshake_done = false; impl_->verified_peer_digest.clear(); }
        return false;
      }
      out += count;
      remaining -= static_cast<std::uint32_t>(count);
    }
    return true;
  }

#else // !WININSPECT_HAVE_OPENSSL

  // ── Stub implementation (no OpenSSL) ────────────────────────────────────────

  struct TlsSession::Impl
  {
  };

  TlsSession::TlsSession() : impl_(new Impl) {}
  TlsSession::~TlsSession() = default;

  bool TlsSession::is_initialized() const
  {
    return false;
  }

  bool TlsSession::generate_self_signed_cert(const std::string&, std::string&, std::string&)
  {
    LOG_ERROR("TLS: not available (build with -DWININSPECT_USE_OPENSSL=ON)");
    return false;
  }

  bool TlsSession::init_server(const std::string&, const std::string&)
  {
    LOG_ERROR("TLS: not available (build with -DWININSPECT_USE_OPENSSL=ON)");
    return false;
  }

  bool TlsSession::init_client()
  {
    LOG_ERROR("TLS: not available (build with -DWININSPECT_USE_OPENSSL=ON)");
    return false;
  }
  bool TlsSession::init_server_mtls(const std::string&, const std::string&,
                                    const std::string&)
  {
    return false;
  }
  bool TlsSession::init_client_mtls(const std::string&, const std::string&,
                                    const std::string&, const std::string&)
  {
    return false;
  }
  bool TlsSession::peer_authenticated() const
  {
    return false;
  }
  std::string TlsSession::peer_cert_sha256() const
  {
    return {};
  }

  bool TlsSession::handshake(uintptr_t)
  {
    return false;
  }
  bool TlsSession::set_io_deadline(uintptr_t, IoDeadline)
  {
    return false;
  }
  bool TlsSession::send(uintptr_t, const std::vector<uint8_t>&)
  {
    return false;
  }
  bool TlsSession::recv(uintptr_t, std::vector<uint8_t>&)
  {
    return false;
  }
  bool TlsSession::recv_exact(uintptr_t, void*, std::uint32_t)
  {
    return false;
  }

#endif // WININSPECT_HAVE_OPENSSL

} // namespace wininspect
