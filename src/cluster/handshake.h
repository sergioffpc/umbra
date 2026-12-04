// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The greetings that open each connection between a render node and its
// coordinator, written once for every transport; the handshake they make
// is in include/umbra/cluster/transport.h. Each step is a function of its
// own, so that a transport in memory runs both ends' steps in turn, in one
// thread, and a TCP transport runs each end's on its own machine.

#ifndef UMBRA_CLUSTER_HANDSHAKE_H_
#define UMBRA_CLUSTER_HANDSHAKE_H_

#include <chrono>
#include <cstdint>
#include <expected>
#include <string_view>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// A hello or a welcome: its fields after the magic, each fixed field a
// little-endian 32-bit number on the wire, each string of the build a
// little-endian 32-bit length and its bytes (kMaxGreetingBytes at most).
struct Greeting {
  // The protocol version of the end that sends it.
  std::uint32_t version = kProtocolVersion;
  // The connection it opens.
  ConnectionRole role = ConnectionRole::kControl;
  // The render node's session id: 0 in a control connection's hello, which asks
  // for one, and in a welcome that refuses; the id the control connection's
  // welcome gave otherwise.
  std::uint32_t session = 0;
  // The build of umbra of the end that sends it, ThisBuild but in a test
  // of the refusal of another; each of its strings printable ASCII of at
  // most kMaxBuildFieldBytes.
  Build build;
};

// Sends `greeting` as a message of `kind`, kHello or kWelcome. Fails with
// kInvalidArgument, before anything is sent, when a string of its build is
// not printable ASCII or is longer than kMaxBuildFieldBytes.
[[nodiscard]] std::expected<void, core::Error> SendGreeting(
    Connection& connection, MessageKind kind, const Greeting& greeting);

// The render node's second step, after it sent `hello`: waits at most `timeout`
// for the coordinator's welcome and checks it, giving the session id. Fails
// with kFailedPrecondition when its version or its build is not hello's,
// naming both; with kUnavailable when none comes, when it is not a
// welcome, or when its role or session do not answer hello.
[[nodiscard]] std::expected<std::uint32_t, core::Error> AwaitWelcome(
    Connection& connection, const Greeting& hello,
    std::chrono::milliseconds timeout);

// The coordinator's step: waits at most `timeout` for a render node's hello and
// checks it against `version` and `build`, the coordinator's own, giving
// it. When either differs, it sends a welcome of its own version and build
// and of session 0, closes the connection and fails with
// kFailedPrecondition, naming both; it fails with kUnavailable when no
// hello comes or it is not one.
[[nodiscard]] std::expected<Greeting, core::Error> AwaitHello(
    Connection& connection, std::uint32_t version, const Build& build,
    std::chrono::milliseconds timeout);

// Warns that the coordinator refused the connection from `peer`, for
// `reason`. A refused render node does not stop the coordinator, so the warning
// is the error's only report.
void WarnRefused(const Endpoint& peer, const core::Error& reason);

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_HANDSHAKE_H_
