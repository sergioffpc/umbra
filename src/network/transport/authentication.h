// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The steps with which each end proves that it holds the cluster token, and
// checks the proof of the other. They follow the greetings.
// include/umbra/network/transport/token.h explains the exchange, and what a
// challenge, a nonce and a proof are.
//
// Each step is a function of its own, and the two ends take turns:
//
//   coordinator node                 render node
//   1. SendTokenChallenge  ───────▶
//                          ◀───────  2. AnswerTokenChallenge
//   3. JudgeTokenAnswer    ───────▶
//                                    4. AwaitTokenVerdict
//
// Over TCP, each end runs its two steps in its own process. Because the steps
// are separate, the tests can also run all four in turn in one thread, over the
// transport in memory (tests/network/transport/in_memory_transport.h).
//
// A refusal fails with kFailedPrecondition, and the error says why. Trying
// again gives the same refusal, as with an end of another build.

#pragma once

#include <chrono>
#include <expected>
#include <optional>

#include "handshake.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/token.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// What a render node keeps of the exchange between its answer and the
// verdict: the challenge it answers and the nonce it draws.
struct TokenExchange {
  // The coordinator node's challenge.
  Challenge challenge;
  // The render node's nonce, which the coordinator node's proof covers.
  Nonce nonce{};
};

// The coordinator node's first step. Sends its challenge and returns it. The
// challenge says whether the coordinator node holds `token`. It carries a nonce
// drawn for this connection.
[[nodiscard]] std::expected<Challenge, base::core::Error> SendTokenChallenge(
    Connection& connection, const std::optional<ClusterToken>& token);

// The render node's first step, after the welcome. Waits at most `timeout`
// for the coordinator node's challenge, and answers it. The answer carries the
// render node's own nonce and its proof of `token`. The proof covers the
// challenge and `hello`, the greeting the render node sends. Fails with:
//
// - kFailedPrecondition when one end holds a token and the other holds
//   none, after the render node sends its answer;
// - kPeerGone when the connection closes or resets first;
// - kUnavailable when no challenge comes in time.
[[nodiscard]] std::expected<TokenExchange, base::core::Error>
AnswerTokenChallenge(Connection& connection, const Greeting& hello,
                     const std::optional<ClusterToken>& token,
                     std::chrono::milliseconds timeout);

// The coordinator node's second step. Waits at most `timeout` for the answer to
// `challenge`, which follows the welcome to `hello`. Checks the answer's
// proof against `token`, in constant time. Then the coordinator node does one
// of two things:
//
// - accepts the render node, with its own proof over the render node's
//   nonce;
// - refuses the render node, closes the connection, and fails with
//   kFailedPrecondition. The error names a wrong proof, or a token on one
//   end alone.
//
// Fails with kPeerGone when the connection closes or resets first. Fails
// with kUnavailable when no answer comes in time.
[[nodiscard]] std::expected<void, base::core::Error> JudgeTokenAnswer(
    Connection& connection, const Challenge& challenge, const Greeting& hello,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout);

// The render node's second step. Waits at most `timeout` for the verdict
// on its answer of `exchange`. Checks the coordinator node's proof against
// `token`, in constant time. Fails with:
//
// - kFailedPrecondition when the coordinator node refuses the render node, or
//   the coordinator node's proof is wrong, naming why;
// - kPeerGone when the connection closes or resets first;
// - kUnavailable when no verdict comes in time.
[[nodiscard]] std::expected<void, base::core::Error> AwaitTokenVerdict(
    Connection& connection, const TokenExchange& exchange,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout);

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
