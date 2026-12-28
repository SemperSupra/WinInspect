#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wininspectd {

  // Native named-pipe payload limit; checked before any allocation or
  // truncating size_t -> uint32_t cast.
  inline constexpr std::size_t kMaxPipeMessageBytes = 10u * 1024u * 1024u;
  [[nodiscard]] inline constexpr bool valid_pipe_message_size(std::size_t n) noexcept
  {
    return n != 0 && n <= kMaxPipeMessageBytes;
  }
  static_assert(!valid_pipe_message_size(0));
  static_assert(valid_pipe_message_size(1));
  static_assert(valid_pipe_message_size(kMaxPipeMessageBytes));
  static_assert(!valid_pipe_message_size(kMaxPipeMessageBytes + 1));
  static_assert(!valid_pipe_message_size(static_cast<std::size_t>(UINT32_MAX)));

  struct PipeMessage
  {
    std::string json;
  };

  [[nodiscard]] bool pipe_read_message(void* hPipe, PipeMessage& out);
  bool pipe_write_message(void* hPipe, const std::string& json);
  // (nodiscard omitted for write — failure on send/goto paths is unrecoverable)

} // namespace wininspectd
