// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages that open each connection between a render node and its
// coordinator, written once for every transport: the greetings, whose
// handshake is in include/umbra/cluster/transport.h, and the challenge,
// answer and verdict of the cluster token, whose exchange is in
// include/umbra/cluster/token.h. This file reads and writes them, and
// checks the greetings; the token's proofs are computed and checked in
// src/cluster/authentication.h, so that the fuzz target of these parsers
// (fuzz/cluster_connection_fuzzer.cc) needs no cryptography. Each step is a
// function of its own, so that the tests' transport in memory
// (tests/cluster/in_memory_transport.h) runs both ends' steps
// in turn, in one thread, and a TCP transport runs each end's on its own
// machine.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The role a greeting gives its connection: the render node's one
// connection, small messages and films in chunks. A render node has had
// one connection to its coordinator since
// docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md, so
// this is the one role there is; the greetings still carry it, since their
// layout must stay the same in every build for two builds to refuse each
// other (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
inline constexpr std::uint32_t kControlRole = 1;

// A hello or a welcome: its fields after the magic, each fixed field a
// little-endian 32-bit number on the wire, each string of the build a
// little-endian 32-bit length and its bytes (kMaxGreetingBytes at most).
// Its layout is the same in every build (include/umbra/cluster/message.h).
struct Greeting {
  // The role of the connection it opens: kControlRole, unless the peer is
  // not umbra.
  std::uint32_t role = kControlRole;
  // The render node's session id: 0 in a hello, which asks for one, and in
  // a welcome that refuses; the id the welcome gives otherwise.
  std::uint32_t session = 0;
  // The build of umbra of the end that sends it, ThisBuild but in a test
  // of the refusal of another; each of its strings printable ASCII of at
  // most kMaxBuildFieldBytes.
  Build build;
};

// A nonce of the token's challenge or answer (include/umbra/cluster/token.h).
using Nonce = std::array<std::byte, kNonceBytes>;

// A proof of the cluster token: an HMAC-SHA-256 tag.
using Proof = std::array<std::byte, kProofBytes>;

// Whether an end holds a cluster token: the first field of a challenge
// and of an answer, a little-endian 32-bit 0 or 1 on the wire.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class TokenHeld : std::uint32_t {
  // The end holds none: its cluster is open to any machine.
  kNo = 0,
  // The end holds one, and proves it.
  kYes = 1,
};

// kChallenge, the coordinator's, after its welcome.
struct Challenge {
  // Whether the coordinator holds a cluster token.
  TokenHeld token = TokenHeld::kNo;
  // The nonce the render node's proof covers, drawn for this connection.
  Nonce nonce{};
};

// kAnswer, the render node's.
struct Answer {
  // Whether the render node holds a cluster token.
  TokenHeld token = TokenHeld::kNo;
  // The nonce the coordinator's proof covers, drawn for this connection.
  Nonce nonce{};
  // The render node's proof; zeros without a token.
  Proof proof{};
};

// What the coordinator decides on an answer, a little-endian 32-bit number
// on the wire.
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class Verdict : std::uint32_t {
  // The render node joins; the coordinator's proof follows, when it holds
  // a token.
  kAccepted = 0,
  // The render node's proof is not of the coordinator's token: another
  // token, or an answer to another connection's challenge.
  kWrongProof = 1,
  // The coordinator holds a token and the render node none.
  kTokenMissing = 2,
  // The render node holds a token and the coordinator none.
  kTokenUnexpected = 3,
};

// kVerdict, the coordinator's answer to the answer.
struct TokenVerdict {
  // Whether the render node joins, and why not.
  Verdict verdict = Verdict::kAccepted;
  // The coordinator's proof, when it accepts with a token; zeros otherwise.
  Proof proof{};
};

// The payload of `greeting`, as SendGreeting sends it: what a render
// node's proof covers of its hello. Fails as SendGreeting does.
[[nodiscard]] std::expected<std::vector<std::byte>, core::Error> EncodeGreeting(
    const Greeting& greeting);

// Sends `greeting` as a message of `kind`, kHello or kWelcome. Fails with
// kInvalidArgument, before anything is sent, when a string of its build is
// not printable ASCII or is longer than kMaxBuildFieldBytes.
[[nodiscard]] std::expected<void, core::Error> SendGreeting(
    Connection& connection, MessageKind kind, const Greeting& greeting);

// The render node's second step, after it sent `hello`: waits at most `timeout`
// for the coordinator's welcome and checks it, giving the session id. Fails
// with kFailedPrecondition when its build is not hello's, naming both; with
// kPeerGone when the connection closes or is reset first; with kUnavailable
// when none comes in time, when it is not a welcome, or when its role or
// session do not answer hello.
[[nodiscard]] std::expected<std::uint32_t, core::Error> AwaitWelcome(
    Connection& connection, const Greeting& hello,
    std::chrono::milliseconds timeout);

// The coordinator's step: waits at most `timeout` for a render node's hello and
// checks it against `build`, the coordinator's own, giving it. When the
// builds differ, it sends a welcome of its own build and of session 0,
// closes the connection and fails with kFailedPrecondition, naming both; it
// fails with kPeerGone when the connection closes or is reset first, and with
// kUnavailable when no hello comes in time or it is not one.
[[nodiscard]] std::expected<Greeting, core::Error> AwaitHello(
    Connection& connection, const Build& build,
    std::chrono::milliseconds timeout);

// Sends `challenge` as kChallenge.
[[nodiscard]] std::expected<void, core::Error> SendChallenge(
    Connection& connection, const Challenge& challenge);

// Waits at most `timeout` for the coordinator's challenge. Fails with
// kPeerGone when the connection closes or is reset first, and with
// kUnavailable when none comes in time, or it is not a challenge of
// kChallengeBytes whose first field is 0 or 1.
[[nodiscard]] std::expected<Challenge, core::Error> AwaitChallenge(
    Connection& connection, std::chrono::milliseconds timeout);

// Sends `answer` as kAnswer.
[[nodiscard]] std::expected<void, core::Error> SendAnswer(
    Connection& connection, const Answer& answer);

// Waits at most `timeout` for the render node's answer. Fails with
// kPeerGone when the connection closes or is reset first, and with
// kUnavailable when none comes in time, or it is not an answer of
// kAnswerBytes whose first field is 0 or 1.
[[nodiscard]] std::expected<Answer, core::Error> AwaitAnswer(
    Connection& connection, std::chrono::milliseconds timeout);

// Sends `verdict` as kVerdict.
[[nodiscard]] std::expected<void, core::Error> SendVerdict(
    Connection& connection, const TokenVerdict& verdict);

// Waits at most `timeout` for the coordinator's verdict. Fails with
// kPeerGone when the connection closes or is reset first, and with
// kUnavailable when none comes in time, or it is not a verdict of
// kVerdictBytes whose first field is a Verdict.
[[nodiscard]] std::expected<TokenVerdict, core::Error> AwaitVerdict(
    Connection& connection, std::chrono::milliseconds timeout);

// The error of a handshake that failed for `reason`, of kind `code`:
// kPeerGone when the peer closed or reset the connection.
[[nodiscard]] core::Error HandshakeFailed(
    std::string_view reason,
    core::ErrorCode code = core::ErrorCode::kUnavailable);

// Warns that the coordinator refused the connection from `peer`, for
// `reason`. A refused render node does not stop the coordinator, so the warning
// is the error's only report.
void WarnRefused(const Endpoint& peer, const core::Error& reason);

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END
