// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The error that every umbra operation returns when it can fail. This file
// owns how umbra reports a failure: as a value that the function returns.
//
// The problem. Many operations can fail through no fault of the program: a
// file is missing, a GPU runs out of memory, a machine leaves the network. The
// function that notices often cannot decide what to do about it. Its caller
// can: it may try something else, or stop and tell the user. So the failure
// has to travel from the one to the other, and nobody may lose it on the way.
//
// How a failure travels. A function that can fail returns a
// std::expected<T, Error>. It holds one of two things: the result, of type T,
// or an Error. The caller has to look which one it got before it can use the
// result, and the compiler refuses code that ignores the answer. umbra throws
// no exceptions, so no failure passes a function unseen: the return type says
// that the function can fail.
//
// What an error says. An Error speaks to two readers, so it has two parts:
//
// - a code, for the program. Code that calls the function can test it, and
//   act on it;
// - a message, for a person. It is one line, and says what failed and why.
//
// For example, when a scene file does not exist, the code is kNotFound and the
// message names the file. The program acts on the code, and never searches the
// message for words.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// The kind of a failure, for callers that act on it.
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

// A failure: its kind, and a message that explains it. Discarding an Error
// that a function returns is a compile error.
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
  // What kind of failure it is, for callers that act on it.
  ErrorCode code_;
  // What failed and why, for a person. It is one line that names the
  // value or the call at fault. The caller may prefix it with its own
  // context.
  std::string message_;
};

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
