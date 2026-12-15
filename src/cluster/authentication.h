// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The steps of the cluster token's challenge-response, after the
// greetings: each end's proof, computed and checked
// (include/umbra/cluster/token.h). As the greetings' steps
// (src/cluster/handshake.h), each is a function of its own, so that a
// tests' transport in memory (tests/cluster/in_memory_transport.h) runs
// both ends' in turn, in one thread:
//
//   coordinator: SendTokenChallenge          after its welcome
//   render node: AnswerTokenChallenge        after the welcome
//   coordinator: JudgeTokenAnswer
//   render node: AwaitTokenVerdict
//
// A refusal fails with kFailedPrecondition, naming why: the render node or
// the coordinator would be refused on every try, as one of another build.

#pragma once

#include <chrono>
#include <expected>
#include <optional>

#include "handshake.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/token.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// What a render node keeps of the exchange between its answer and the
// verdict: the challenge it answered and the nonce it drew.
struct TokenExchange {
  // The coordinator's challenge.
  Challenge challenge;
  // The render node's nonce, which the coordinator's proof covers.
  Nonce nonce{};
};

// The coordinator's first step: sends its challenge, saying whether it
// holds `token`, with a nonce drawn for this connection, and gives it.
[[nodiscard]] std::expected<Challenge, core::Error> SendTokenChallenge(
    Connection& connection, const std::optional<ClusterToken>& token);

// The render node's first step, after the welcome: waits at most `timeout`
// for the coordinator's challenge, and answers it with its own nonce and
// its proof of `token` over the challenge and `hello`, the greeting it
// sent. Fails with kFailedPrecondition when one end holds a token and the
// other none, once it has sent its answer, which says whether it holds
// one; with kPeerGone when the connection closes or is reset first; with
// kUnavailable when no challenge comes in time.
[[nodiscard]] std::expected<TokenExchange, core::Error> AnswerTokenChallenge(
    Connection& connection, const Greeting& hello,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout);

// The coordinator's second step: waits at most `timeout` for the answer to
// `challenge`, which it sent after `hello`'s welcome, and checks its proof
// against `token`, in constant time. Accepts it with its own proof over
// the render node's nonce, or refuses it, closing the connection, and
// fails with kFailedPrecondition, naming why: a wrong proof, or a token on
// one end alone. Fails with kPeerGone when the connection closes or is
// reset first, and with kUnavailable when no answer comes in time.
[[nodiscard]] std::expected<void, core::Error> JudgeTokenAnswer(
    Connection& connection, const Challenge& challenge, const Greeting& hello,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout);

// The render node's second step: waits at most `timeout` for the verdict
// on its answer of `exchange`, and checks the coordinator's proof against
// `token`, in constant time. Fails with kFailedPrecondition when the
// coordinator refused the render node, saying why, or its proof is wrong;
// with kPeerGone when the connection closes or is reset first; with
// kUnavailable when no verdict comes in time.
[[nodiscard]] std::expected<void, core::Error> AwaitTokenVerdict(
    Connection& connection, const TokenExchange& exchange,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout);

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END
