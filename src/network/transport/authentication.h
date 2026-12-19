// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The steps of the cluster token's challenge-response, which follow the
// greetings. The steps compute and check each end's proof. The exchange
// itself is in include/umbra/network/transport/token.h, which owns it.
//
// Each step is a function of its own, as the greetings' steps are
// (src/network/transport/handshake.h). The tests' transport in memory
// (tests/network/transport/in_memory_transport.h) then runs the steps of both
// ends in turn, in one thread. The steps run in this order:
//
//   coordinator node: SendTokenChallenge     after its welcome
//   render node:      AnswerTokenChallenge   after the welcome
//   coordinator node: JudgeTokenAnswer
//   render node:      AwaitTokenVerdict
//
// A refusal fails with kFailedPrecondition and names why. Every retry is
// refused the same way, as for an end of another build.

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
