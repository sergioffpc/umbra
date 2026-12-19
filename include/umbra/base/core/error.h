// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The error that every fallible umbra operation returns, as
// std::expected<T, Error>. It holds a code that a caller can act on, and a
// message that a person can read.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// Is the category of an error, for callers that react to it in code.
enum class ErrorCode : std::uint8_t {
  // The caller passed a value outside the function's contract.
  kInvalidArgument,
  // A requested entity does not exist, such as a file, an asset or a key.
  kNotFound,
  // A value or index is outside the representable or valid range.
  kOutOfRange,
  // The operating system or a library failed to perform an operation.
  kUnavailable,
  // The operation was refused for what it asked. Asking again unchanged is
  // refused again. An example is a peer of another build of umbra.
  kFailedPrecondition,
  // An invariant of umbra itself was broken.
  kInternal,
  // What was asked does not fit the memory there is for it. An example is a
  // frame's render data on a device.
  kResourceExhausted,
  // The peer of a connection is not there. Nothing listens at its address,
  // or the peer closed or reset the connection. A peer that is only silent
  // is kUnavailable.
  kPeerGone,
};

// Is the error of every fallible umbra operation, returned as
// std::expected<T, Error>. Exceptions are disabled, so errors are values.
// Discarding one is a compile error.
class [[nodiscard]] Error {
 public:
  // Makes an error of kind `code`, explained by `message`.
  Error(ErrorCode code, std::string message);

  // See code_.
  [[nodiscard]] ErrorCode code() const { return code_; }
  // See message_. The view lives as long as the Error.
  [[nodiscard]] std::string_view message() const UMBRA_LIFETIMEBOUND {
    return message_;
  }

 private:
  // Says what kind of failure it is, for callers that react to it.
  ErrorCode code_;
  // Says what failed and why, for a person. It is one line that names the
  // value or the call at fault. The caller may prefix it with its own
  // context.
  std::string message_;
};

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
