#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// Source-bound freshness fence for externally provisioned mTLS role policy.
// An observed change permanently invalidates this listener's authority.
// Reconfiguration requires a deliberately new listener and new TLS sessions.

#include <atomic>
#include <cstddef>
#include <fstream>
#include <string>
#include <utility>

namespace wininspectd {

class RolePolicyFreshness final {
public:
  static constexpr std::size_t kMaxPolicyBytes = 1024 * 1024;

  RolePolicyFreshness(std::string path, std::string startup_content)
      : path_(std::move(path)), startup_content_(std::move(startup_content))
  {
    if (path_.empty() || path_.find('\0') != std::string::npos ||
        startup_content_.empty() || startup_content_.size() > kMaxPolicyBytes)
      revoked_.store(true, std::memory_order_release);
  }

  RolePolicyFreshness(const RolePolicyFreshness&) = delete;
  RolePolicyFreshness& operator=(const RolePolicyFreshness&) = delete;

  // Check at listener admission, before each RPC, and at final actuation.
  // File I/O can fail (including non-atomic policy replacement): deny the
  // entire listener rather than silently retaining the old role mapping.
  // This detects observed content changes, not transient change-and-revert
  // between checks and not changes to issuer CRLs/OCSP.
  [[nodiscard]] bool current() const noexcept
  {
    if (revoked_.load(std::memory_order_acquire))
      return false;
    try {
      std::ifstream input(path_, std::ios::binary | std::ios::ate);
      if (!input)
        return revoke();
      const auto length = input.tellg();
      if (length <= 0 || length > std::streamoff(kMaxPolicyBytes) ||
          static_cast<std::size_t>(length) != startup_content_.size())
        return revoke();
      std::string observed(startup_content_.size(), '\0');
      input.seekg(0, std::ios::beg);
      if (!input.read(observed.data(), static_cast<std::streamsize>(observed.size())) ||
          input.peek() != std::char_traits<char>::eof() ||
          observed != startup_content_)
        return revoke();
      return !revoked_.load(std::memory_order_acquire);
    } catch (...) {
      return revoke();
    }
  }

  [[nodiscard]] bool revoked() const noexcept
  {
    return revoked_.load(std::memory_order_acquire);
  }

private:
  [[nodiscard]] bool revoke() const noexcept
  {
    revoked_.store(true, std::memory_order_release);
    return false;
  }

  const std::string path_;
  const std::string startup_content_;
  mutable std::atomic<bool> revoked_{false};
};

} // namespace wininspectd
