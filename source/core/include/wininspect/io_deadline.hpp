#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Absolute monotonic deadline for an explicitly nonblocking, borrowed socket.
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <algorithm>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#include <fcntl.h>
#include <cerrno>
#endif

namespace wininspect {
  using IoClock = std::chrono::steady_clock;
  using IoDeadline = IoClock::time_point;
  enum class IoStep { Complete, Read, Write, Retry, Failed };
#ifdef _WIN32
  using IoSocket = SOCKET;
  inline bool io_valid(IoSocket s) { return s != INVALID_SOCKET; }
  inline bool io_interrupted() { return WSAGetLastError() == WSAEINTR; }
  inline bool io_would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
  inline bool io_nonblocking(IoSocket s) { u_long mode = 1; return io_valid(s) && ioctlsocket(s, FIONBIO, &mode) == 0; }
#else
  using IoSocket = int;
  inline bool io_valid(IoSocket s) { return s >= 0 && s < FD_SETSIZE; }
  inline bool io_interrupted() { return errno == EINTR; }
  inline bool io_would_block() { return errno == EAGAIN || errno == EWOULDBLOCK; }
  inline bool io_nonblocking(IoSocket s) {
    if (!io_valid(s)) return false;
    const auto flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
  }
#endif
  inline bool io_wait(IoSocket socket, IoDeadline deadline, bool writing) {
    if (!io_valid(socket)) return false;
    while (IoClock::now() < deadline) {
      const auto now = IoClock::now();
      const auto interval = (std::min)(deadline - now, IoClock::duration(std::chrono::seconds(1)));
      if (interval <= IoClock::duration::zero()) return false;
      const auto us = std::chrono::ceil<std::chrono::microseconds>(interval).count();
      timeval tv{static_cast<long>(us / 1000000), static_cast<long>(us % 1000000)};
      fd_set ready; FD_ZERO(&ready); FD_SET(socket, &ready);
#ifdef _WIN32
      const auto result = select(0, writing ? nullptr : &ready, writing ? &ready : nullptr, nullptr, &tv);
#else
      const auto result = select(socket + 1, writing ? nullptr : &ready, writing ? &ready : nullptr, nullptr, &tv);
#endif
      if (result > 0) return IoClock::now() < deadline;
      if (result < 0 && !io_interrupted()) return false;
    }
    return false;
  }
  // Operation must be nonblocking. The same deadline is retained across
  // all partial progress, retries, and provider WANT_READ/WANT_WRITE.
  template<class Operation>
  bool io_until(IoSocket socket, IoDeadline deadline, Operation operation) {
    if (!io_valid(socket)) return false;
    while (IoClock::now() < deadline) {
      const auto step = operation();
      if (step == IoStep::Complete) return IoClock::now() < deadline;
      if (step == IoStep::Failed) return false;
      if (step == IoStep::Retry) continue;
      if (!io_wait(socket, deadline, step == IoStep::Write)) return false;
    }
    return false;
  }
  inline bool io_read_exact(IoSocket socket, void* destination, std::size_t length, IoDeadline deadline) {
    auto* bytes = static_cast<char*>(destination);
    if (!bytes && length) return false;
    std::size_t done = 0;
    return io_until(socket, deadline, [&] {
      if (done == length) return IoStep::Complete;
      const int wanted = static_cast<int>((std::min)(length - done, std::size_t{65536}));
      const auto count = recv(socket, bytes + done, wanted, 0);
      if (count > 0) { done += static_cast<std::size_t>(count); return done == length ? IoStep::Complete : IoStep::Retry; }
      if (count < 0 && io_interrupted()) return IoStep::Retry;
      if (count < 0 && io_would_block()) return IoStep::Read;
      return IoStep::Failed;
    });
  }
  inline bool io_write_all(IoSocket socket, const void* source, std::size_t length, IoDeadline deadline) {
    const auto* bytes = static_cast<const char*>(source);
    if (!bytes && length) return false;
    std::size_t done = 0;
    return io_until(socket, deadline, [&] {
      if (done == length) return IoStep::Complete;
      const int wanted = static_cast<int>((std::min)(length - done, std::size_t{65536}));
#ifdef MSG_NOSIGNAL
      const auto count = send(socket, bytes + done, wanted, MSG_NOSIGNAL);
#else
      const auto count = send(socket, bytes + done, wanted, 0);
#endif
      if (count > 0) { done += static_cast<std::size_t>(count); return done == length ? IoStep::Complete : IoStep::Retry; }
      if (count < 0 && io_interrupted()) return IoStep::Retry;
      if (count < 0 && io_would_block()) return IoStep::Write;
      return IoStep::Failed;
    });
  }
}
