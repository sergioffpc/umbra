// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The error every fallible umbra operation returns, as
// std::expected<T, Error>: a code a caller can act on and a message a person
// can read.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// The category of an error, for callers that react to it programmatically.
enum class ErrorCode : std::uint8_t {
  // The caller passed a value outside the function's contract.
  kInvalidArgument,
  // A requested entity (file, asset, key) does not exist.
  kNotFound,
  // A value or index is outside the representable or valid range.
  kOutOfRange,
  // The operating system or a library failed to perform an operation.
  kUnavailable,
  // The operation was refused for what it was asked of, and asking again
  // unchanged is refused again: a peer of another build of umbra.
  kFailedPrecondition,
  // An invariant of umbra itself was broken.
  kInternal,
  // What was asked does not fit the memory there is for it: a frame's
  // render data on a device.
  kResourceExhausted,
  // The peer of a connection is not there: nothing listens at its address,
  // or it closed or reset the connection. A peer that is only silent is
  // kUnavailable.
  kPeerGone,
};

// The error of every fallible umbra operation, returned as
// std::expected<T, Error>. Exceptions are disabled: errors are values, and
// discarding one is an error.
class [[nodiscard]] Error {
 public:
  // An error of kind `code`, explained by `message`.
  Error(ErrorCode code, std::string message);

  // See code_.
  [[nodiscard]] ErrorCode code() const { return code_; }
  // See message_. The view lives as long as the Error.
  [[nodiscard]] std::string_view message() const UMBRA_LIFETIMEBOUND {
    return message_;
  }

 private:
  // What kind of failure it is, for callers that react to it.
  ErrorCode code_;
  // What failed and why, for a person: one line naming the value or the call
  // at fault, which the caller may prefix with its own context.
  std::string message_;
};

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END
