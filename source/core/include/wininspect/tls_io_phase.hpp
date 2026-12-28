#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
#include "io_deadline.hpp"
#include <optional>
#include <openssl/ssl.h>
#include <openssl/err.h>

namespace wininspect {
  // Perform the same OpenSSL operation on WANT_READ/WANT_WRITE. Never reset
  // its absolute phase budget or fall back to blocking I/O.
  template<class Operation>
  int ssl_phase(SSL* ssl, uintptr_t socket, const std::optional<IoDeadline>& deadline,
                Operation operation)
  {
    if (!deadline) return operation();
    int value = -1;
    const bool ok = io_until(static_cast<IoSocket>(socket), *deadline, [&] {
      ERR_clear_error();
      value = operation();
      if (value > 0) return IoStep::Complete;
      const int error = SSL_get_error(ssl, value);
      if (error == SSL_ERROR_WANT_READ) return IoStep::Read;
      if (error == SSL_ERROR_WANT_WRITE) return IoStep::Write;
      return IoStep::Failed;
    });
    return ok ? value : -1;
  }
}
