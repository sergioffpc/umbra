// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages that open a connection between a render node and its coordinator
// node: how to send each one, and how to wait for it and check it. There are
// two groups:
//
// - the greetings, hello and welcome
//   (include/umbra/network/transport/transport.h explains the handshake);
// - the challenge, the answer and the verdict of the cluster token
//   (include/umbra/network/transport/token.h explains the exchange).
//
// This file only moves the proofs of the token, as bytes.
// src/network/transport/authentication.h computes and checks them. So the fuzz
// target, which feeds random bytes to the code that reads these messages
// (fuzz/cluster_connection_fuzzer.cc), needs no cryptography.
//
// Each step of the handshake is a function of its own. Over TCP, each end runs
// its steps in its own process. The tests can also run the steps of both ends
// in turn, in one thread, over the transport in memory
// (tests/network/transport/in_memory_transport.h).

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The role that a greeting gives its connection: what the connection is for. A
// render node has one connection to its coordinator node, which carries
// everything
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
// So this is the only role. The greetings hold it all the same, because their
// layout is the same in every build, so that two builds can refuse each other
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
inline constexpr std::uint32_t kControlRole = 1;

// A hello or a welcome: the fields that follow the magic. As it crosses, each
// fixed field is a little-endian 32-bit number. Each string is a
// little-endian 32-bit length, then its bytes. A greeting takes at most
// kMaxGreetingBytes. Its layout is the same in every build up to the
// commit, and a hello's host follows it
// (include/umbra/network/transport/message.h).
struct Greeting {
  // The role of the connection the greeting opens. It is kControlRole,
  // unless the peer is not umbra.
  std::uint32_t role = kControlRole;
  // The render node's id. A hello holds the id of no render node, 0, to
  // ask for one. A welcome holds the id it gives, or 0 when it refuses.
  base::identity::RenderNodeId render_node = base::identity::kNoRenderNode;
  // The build of the end that sends the greeting. It is ThisBuild
  // (include/umbra/base/core/build.h), except in a test that another build is
  // refused. Each of its strings is printable ASCII of at most
  // kMaxBuildFieldBytes.
  base::core::Build build;
  // The host name of the render node's machine, in a hello: printable ASCII
  // of at most kMaxHostBytes. A welcome names no host, and neither does a
  // hello that ends at the commit
  // (docs/adr/0077-a-hello-names-the-render-nodes-host.md). An empty name
  // takes no byte on the wire: the greeting ends at the commit.
  base::identity::HostName host;
};

// A nonce of the token's challenge or answer: random bytes drawn for one
// connection (include/umbra/network/transport/token.h).
using Nonce = std::array<std::byte, kNonceBytes>;

// A proof that an end holds the cluster token: an HMAC-SHA-256 tag
// (include/umbra/base/bridge/sodium/sodium.h).
// src/network/transport/authentication.cc says what it covers.
using Proof = std::array<std::byte, kProofBytes>;

// Whether an end holds a cluster token. It is the first field of a
// challenge and of an answer: a little-endian 32-bit 0 or 1 on the wire.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class TokenHeld : std::uint32_t {
  // The end holds no token. Its cluster is open to any machine.
  kNo = 0,
  // The end holds a token, and proves it.
  kYes = 1,
};

// The coordinator node's kChallenge message, which follows its welcome.
struct Challenge {
  // Whether the coordinator node holds a cluster token.
  TokenHeld token = TokenHeld::kNo;
  // The nonce the render node's proof covers, drawn for this connection.
  Nonce nonce{};
};

// The render node's kAnswer message, its reply to the challenge.
struct Answer {
  // Whether the render node holds a cluster token.
  TokenHeld token = TokenHeld::kNo;
  // The nonce the coordinator node's proof covers, drawn for this connection.
  Nonce nonce{};
  // The render node's proof. It is all zeros when either end holds no
  // token.
  Proof proof{};
};

// What the coordinator node decides on an answer. On the wire it is a
// little-endian 32-bit number.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class Verdict : std::uint32_t {
  // The render node joins. The verdict carries the coordinator node's proof
  // when the coordinator node holds a token.
  kAccepted = 0,
  // The render node's proof does not match the coordinator node's token. The
  // render node holds another token, or replays an answer to another
  // connection's challenge.
  kWrongProof = 1,
  // The coordinator node holds a token and the render node none.
  kTokenMissing = 2,
  // The render node holds a token and the coordinator node none.
  kTokenUnexpected = 3,
};

// The coordinator node's kVerdict message, its reply to the answer.
struct TokenVerdict {
  // Whether the render node joins, and if not, why.
  Verdict verdict = Verdict::kAccepted;
  // The coordinator node's proof when it accepts and holds a token. It is all
  // zeros otherwise.
  Proof proof{};
};

// Encodes `greeting` as SendGreeting sends it. A render node's proof covers
// this payload of its hello. Fails as SendGreeting does.
[[nodiscard]] std::expected<std::vector<std::byte>, base::core::Error>
EncodeGreeting(const Greeting& greeting);

// Sends `greeting` as a message of `kind`, kHello or kWelcome. Fails with
// kInvalidArgument, and sends nothing, when a string is not printable ASCII
// or is over its limit: kMaxBuildFieldBytes for a string of the build,
// kMaxHostBytes for the host.
[[nodiscard]] std::expected<void, base::core::Error> SendGreeting(
    Connection& connection, MessageKind kind, const Greeting& greeting);

// The render node's second step, after it sends `hello`. Waits at most
// `timeout` for the coordinator node's welcome, checks it, and returns the
// render node's id. Fails with:
//
// - kFailedPrecondition when the welcome's build differs from the hello's,
//   naming both;
// - kPeerGone when the connection closes or resets first;
// - kUnavailable when no welcome comes in time, the message is not a
//   welcome, or its role or its id do not answer the hello.
[[nodiscard]] std::expected<base::identity::RenderNodeId, base::core::Error>
AwaitWelcome(Connection& connection, const Greeting& hello,
             std::chrono::milliseconds timeout);

// The coordinator node's step. Waits at most `timeout` for a render node's
// hello, checks it against `build`, the coordinator node's own, and returns the
// hello. When the builds differ, the coordinator node sends a welcome of its
// own build and the id of no render node. It then closes the connection and
// fails with kFailedPrecondition, naming both builds. A hello that ends at
// the commit is read as one of no host, so a build whose hello holds no host
// is refused this way too. It fails with kPeerGone
// when the connection closes or resets first. It fails with kUnavailable when
// no hello comes in time, or the message is not a hello of kControlRole.
[[nodiscard]] std::expected<Greeting, base::core::Error> AwaitHello(
    Connection& connection, const base::core::Build& build,
    std::chrono::milliseconds timeout);

// Sends `challenge` as a kChallenge message of kChallengeBytes.
[[nodiscard]] std::expected<void, base::core::Error> SendChallenge(
    Connection& connection, const Challenge& challenge);

// Waits at most `timeout` for the coordinator node's challenge. Fails with
// kPeerGone when the connection closes or resets first. Fails with
// kUnavailable when no challenge comes in time. It fails the same way when
// the message is not a challenge of kChallengeBytes whose first field is 0
// or 1.
[[nodiscard]] std::expected<Challenge, base::core::Error> AwaitChallenge(
    Connection& connection, std::chrono::milliseconds timeout);

// Sends `answer` as a kAnswer message of kAnswerBytes.
[[nodiscard]] std::expected<void, base::core::Error> SendAnswer(
    Connection& connection, const Answer& answer);

// Waits at most `timeout` for the render node's answer. Fails with
// kPeerGone when the connection closes or resets first. Fails with
// kUnavailable when no answer comes in time. It fails the same way when the
// message is not an answer of kAnswerBytes whose first field is 0 or 1.
[[nodiscard]] std::expected<Answer, base::core::Error> AwaitAnswer(
    Connection& connection, std::chrono::milliseconds timeout);

// Sends `verdict` as a kVerdict message of kVerdictBytes.
[[nodiscard]] std::expected<void, base::core::Error> SendVerdict(
    Connection& connection, const TokenVerdict& verdict);

// Waits at most `timeout` for the coordinator node's verdict. Fails with
// kPeerGone when the connection closes or resets first. Fails with
// kUnavailable when no verdict comes in time. It fails the same way when the
// message is not a verdict of kVerdictBytes whose first field is a Verdict.
[[nodiscard]] std::expected<TokenVerdict, base::core::Error> AwaitVerdict(
    Connection& connection, std::chrono::milliseconds timeout);

// The error of a handshake that fails for `reason`, with the code `code`.
// The code is kPeerGone when the peer closes or resets the connection, and
// kUnavailable otherwise.
[[nodiscard]] base::core::Error HandshakeFailed(
    std::string_view reason,
    base::core::ErrorCode code = base::core::ErrorCode::kUnavailable);

// Warns that the coordinator node refuses the connection from `peer`, for
// `reason`. A refused render node does not stop the coordinator node. So this
// warning is the only report of the error.
void WarnRefused(const Endpoint& peer, const base::core::Error& reason);

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
