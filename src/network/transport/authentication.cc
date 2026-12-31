// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each end makes its proof that it holds the cluster token, and checks the
// proof of the other. include/umbra/network/transport/token.h explains the
// exchange, and why each part of a proof is there.
//
// 1. A proof is an HMAC-SHA-256 tag, with the token as its key
//    (include/umbra/base/bridge/sodium/sodium.h). With Nc the coordinator
//    node's nonce, Nr the render node's, and ‖ for bytes one after the other,
//    the two proofs are the tags of these bytes:
//
//      render node:       "umbra render node proof" ‖ Nc ‖ Nr ‖ hello
//      coordinator node:  "umbra coordinator proof" ‖ Nr ‖ Nc
//
//    The hello is the payload of the render node's greeting. The parts have no
//    separator between them, and need none. Each label and each nonce has a
//    fixed size, and the hello comes last. So the same bytes cannot be cut into
//    parts in a second way.
// 2. To check a proof, an end computes the right one itself. It compares the
//    two in constant time (base::bridge::sodium::EqualsInConstantTime).
// 3. Before any proof, each end compares whether the two hold a token. If only
//    one does, both refuse, and the verdict of the coordinator node says why.
// 4. When neither holds one, both draw and send their nonces all the same, and
//    the proofs are all zeros. The messages keep one shape, and prove nothing.

#include "authentication.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "handshake.h"
#include "umbra/base/bridge/sodium/sodium.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/token.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// The label of the render node's proof.
constexpr std::string_view kRenderNodeLabel = "umbra render node proof";
// The label of the coordinator node's proof.
constexpr std::string_view kCoordinatorNodeLabel = "umbra coordinator proof";

// The advice an error gives a render node that lacks a token.
constexpr std::string_view kSetToken =
    "set UMBRA_CLUSTER_TOKEN or --cluster-token-file";

// The kFailedPrecondition error of a refusal for `reason`. A retry fails
// the same way.
Error Refusal(std::string reason) {
  return {ErrorCode::kFailedPrecondition, std::move(reason)};
}

// The render node's proof of `token`. It covers the coordinator node's nonce
// `challenge`, the render node's own `nonce`, and `hello`, the payload of
// the render node's hello.
Proof RenderNodeProof(const ClusterToken& token, const Nonce& challenge,
                      const Nonce& nonce, std::span<const std::byte> hello) {
  const std::array<std::span<const std::byte>, 4> parts = {
      std::as_bytes(std::span(kRenderNodeLabel)),
      challenge,
      nonce,
      hello,
  };
  return base::bridge::sodium::HmacSha256(token.bytes(), parts);
}

// The coordinator node's proof of `token`. It covers the render node's nonce
// `answer`, then the coordinator node's own nonce `challenge`.
Proof CoordinatorNodeProof(const ClusterToken& token, const Nonce& answer,
                           const Nonce& challenge) {
  const std::array<std::span<const std::byte>, 3> parts = {
      std::as_bytes(std::span(kCoordinatorNodeLabel)),
      answer,
      challenge,
  };
  return base::bridge::sodium::HmacSha256(token.bytes(), parts);
}

// Draws a nonce from the system's secure random generator.
Nonce DrawNonce() {
  Nonce nonce{};
  base::bridge::sodium::RandomBytes(nonce);
  return nonce;
}

// The render node's error for the coordinator node's `verdict`, which is not
// kAccepted.
Error Refused(Verdict verdict) {
  switch (verdict) {
    case Verdict::kWrongProof:
      return Refusal(
          "the coordinator node refused this render node's cluster token: the "
          "two tokens differ");
    case Verdict::kTokenMissing:
      return Refusal(std::format(
          "the coordinator node requires a cluster token and this render node "
          "has none; {}",
          kSetToken));
    case Verdict::kTokenUnexpected:
      return Refusal(
          "the coordinator node has no cluster token and this render node has "
          "one");
    case Verdict::kAccepted:
      break;
  }
  return Refusal("the coordinator node refused this render node");
}

// Whether an end holds a token, from the end's own `token`.
TokenHeld HeldOf(const std::optional<ClusterToken>& token) {
  return token.has_value() ? TokenHeld::kYes : TokenHeld::kNo;
}

// The coordinator node's verdict on `answer`, the reply to `challenge`. The
// coordinator node checks it against its own `token` and `hello`, the payload
// of the render node's hello.
Verdict Judge(const Answer& answer, const Challenge& challenge,
              std::span<const std::byte> hello,
              const std::optional<ClusterToken>& token) {
  if (!token.has_value()) {
    return answer.token == TokenHeld::kYes ? Verdict::kTokenUnexpected
                                           : Verdict::kAccepted;
  }
  if (answer.token == TokenHeld::kNo) {
    return Verdict::kTokenMissing;
  }
  const Proof expected =
      RenderNodeProof(*token, challenge.nonce, answer.nonce, hello);
  return base::bridge::sodium::EqualsInConstantTime(expected, answer.proof)
             ? Verdict::kAccepted
             : Verdict::kWrongProof;
}

// The coordinator node's error for its own `verdict`, which is not kAccepted.
// The coordinator node's warning gives this reason.
Error RefusedRenderNode(Verdict verdict) {
  switch (verdict) {
    case Verdict::kWrongProof:
      return Refusal(
          "the render node's proof of the cluster token is wrong: it holds "
          "another token, or replayed an old answer");
    case Verdict::kTokenMissing:
      return Refusal(
          "the render node has no cluster token, and this coordinator node "
          "requires one");
    case Verdict::kTokenUnexpected:
      return Refusal(
          "the render node has a cluster token, and this coordinator node has "
          "none");
    case Verdict::kAccepted:
      break;
  }
  return Refusal("the render node was refused");
}

}  // namespace

std::expected<Challenge, Error> SendTokenChallenge(
    Connection& connection, const std::optional<ClusterToken>& token) {
  const Challenge challenge{
      .token = HeldOf(token),
      .nonce = DrawNonce(),
  };
  if (auto sent = SendChallenge(connection, challenge); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  return challenge;
}

std::expected<TokenExchange, Error> AnswerTokenChallenge(
    Connection& connection, const Greeting& hello,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout) {
  auto challenge = AwaitChallenge(connection, timeout);
  if (!challenge.has_value()) {
    return std::unexpected(challenge.error());
  }
  const auto payload = EncodeGreeting(hello);
  if (!payload.has_value()) {
    return std::unexpected(payload.error());
  }
  TokenExchange exchange{.challenge = *challenge, .nonce = DrawNonce()};
  Answer answer{.token = HeldOf(token), .nonce = exchange.nonce};
  const bool challenged = challenge->token == TokenHeld::kYes;
  if (token.has_value() && challenged) {
    answer.proof =
        RenderNodeProof(*token, challenge->nonce, exchange.nonce, *payload);
  }
  if (auto sent = SendAnswer(connection, answer); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (challenged && !token.has_value()) {
    return std::unexpected(Refused(Verdict::kTokenMissing));
  }
  if (!challenged && token.has_value()) {
    return std::unexpected(Refusal(
        "the coordinator node has no cluster token and this render node has "
        "one: a render node with a token renders only for a coordinator node "
        "that proves it holds the same"));
  }
  return exchange;
}

std::expected<void, Error> JudgeTokenAnswer(
    Connection& connection, const Challenge& challenge, const Greeting& hello,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout) {
  const auto answer = AwaitAnswer(connection, timeout);
  if (!answer.has_value()) {
    return std::unexpected(answer.error());
  }
  const auto payload = EncodeGreeting(hello);
  if (!payload.has_value()) {
    return std::unexpected(payload.error());
  }
  TokenVerdict verdict{
      .verdict = Judge(*answer, challenge, *payload, token),
  };
  if (verdict.verdict == Verdict::kAccepted) {
    if (token.has_value()) {
      verdict.proof =
          CoordinatorNodeProof(*token, answer->nonce, challenge.nonce);
    }
    return SendVerdict(connection, verdict);
  }
  // The verdict tells the render node why. The refusal stands whether or
  // not the verdict arrives. A render node that sees a token on one end
  // alone has already closed its end.
  if (const auto told = SendVerdict(connection, verdict); !told.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "cannot tell a refused render node why: {}",
                    told.error().message());
  }
  connection.Close();
  return std::unexpected(RefusedRenderNode(verdict.verdict));
}

std::expected<void, Error> AwaitTokenVerdict(
    Connection& connection, const TokenExchange& exchange,
    const std::optional<ClusterToken>& token,
    std::chrono::milliseconds timeout) {
  const auto verdict = AwaitVerdict(connection, timeout);
  if (!verdict.has_value()) {
    return std::unexpected(verdict.error());
  }
  if (verdict->verdict != Verdict::kAccepted) {
    return std::unexpected(Refused(verdict->verdict));
  }
  if (!token.has_value()) {
    return {};
  }
  const Proof expected =
      CoordinatorNodeProof(*token, exchange.nonce, exchange.challenge.nonce);
  if (!base::bridge::sodium::EqualsInConstantTime(expected, verdict->proof)) {
    return std::unexpected(Refusal(
        "the coordinator node's proof of the cluster token is wrong: it holds "
        "another token"));
  }
  return {};
}

}  // namespace umbra::network::transport
