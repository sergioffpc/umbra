// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each end proves it holds the cluster token, and checks the other's
// proof; the exchange is in include/umbra/cluster/token.h.
//
// 1. Each proof is the HMAC-SHA-256 tag, keyed by the token, of a label
//    that says which end proves, then the other end's nonce, then this
//    end's: "umbra render node proof" ‖ Nc ‖ Nr ‖ hello for the render node,
//    which adds the payload of its hello, and "umbra coordinator proof" ‖
//    Nr ‖ Nc for the coordinator. Every field after the label is of a fixed
//    size but the hello, which comes last, so no two messages are the same
//    bytes.
// 2. A proof is checked by computing the expected one and comparing the
//    two in constant time (ext::sodium::EqualsInConstantTime).
// 3. The flags are compared before any proof: a token on one end alone is
//    refused by both, the coordinator with a verdict that says why.
// 4. Without a token on either end, the nonces are still drawn and sent,
//    and the proofs are zeros: the exchange is the same, and proves
//    nothing.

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
#include "umbra/cluster/connection.h"
#include "umbra/cluster/token.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/ext/sodium/sodium.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;

// The label of the render node's proof.
constexpr std::string_view kRenderNodeLabel = "umbra render node proof";
// The label of the coordinator's proof.
constexpr std::string_view kCoordinatorLabel = "umbra coordinator proof";

// How a render node is told to set its token, in an error.
constexpr std::string_view kSetToken =
    "set UMBRA_CLUSTER_TOKEN or --cluster-token-file";

// The kFailedPrecondition error of a refusal for `reason`.
Error Refusal(std::string reason) {
  return {ErrorCode::kFailedPrecondition, std::move(reason)};
}

// The render node's proof of `token` over the coordinator's nonce
// `challenge`, its own `nonce` and `hello`, the payload of its hello.
Proof RenderNodeProof(const ClusterToken& token, const Nonce& challenge,
                      const Nonce& nonce, std::span<const std::byte> hello) {
  const std::array<std::span<const std::byte>, 4> parts = {
      std::as_bytes(std::span(kRenderNodeLabel)),
      challenge,
      nonce,
      hello,
  };
  return ext::sodium::HmacSha256(token.bytes(), parts);
}

// The coordinator's proof of `token` over the render node's nonce `answer`
// and its own `challenge`.
Proof CoordinatorProof(const ClusterToken& token, const Nonce& answer,
                       const Nonce& challenge) {
  const std::array<std::span<const std::byte>, 3> parts = {
      std::as_bytes(std::span(kCoordinatorLabel)),
      answer,
      challenge,
  };
  return ext::sodium::HmacSha256(token.bytes(), parts);
}

// A nonce drawn from the system's secure random generator.
Nonce DrawNonce() {
  Nonce nonce{};
  ext::sodium::RandomBytes(nonce);
  return nonce;
}

// The refusal by the coordinator, as the render node reports it, of
// `verdict`, which is not kAccepted.
Error Refused(Verdict verdict) {
  switch (verdict) {
    case Verdict::kWrongProof:
      return Refusal(
          "the coordinator refused this render node's cluster token: the "
          "two tokens differ");
    case Verdict::kTokenMissing:
      return Refusal(std::format(
          "the coordinator requires a cluster token and this render node "
          "has none; {}",
          kSetToken));
    case Verdict::kTokenUnexpected:
      return Refusal(
          "the coordinator has no cluster token and this render node has "
          "one");
    case Verdict::kAccepted:
      break;
  }
  return Refusal("the coordinator refused this render node");
}

// Whether `token` is held: of `token`'s end.
TokenHeld HeldOf(const std::optional<ClusterToken>& token) {
  return token.has_value() ? TokenHeld::kYes : TokenHeld::kNo;
}

// The coordinator's verdict on an answer, `answer`, to `challenge` after
// `hello`, against its own `token`.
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
  return ext::sodium::EqualsInConstantTime(expected, answer.proof)
             ? Verdict::kAccepted
             : Verdict::kWrongProof;
}

// Why the coordinator refused a render node for `verdict`, which is not
// kAccepted, as its warning says.
Error RefusedRenderNode(Verdict verdict) {
  switch (verdict) {
    case Verdict::kWrongProof:
      return Refusal(
          "the render node's proof of the cluster token is wrong: it holds "
          "another token, or replayed an old answer");
    case Verdict::kTokenMissing:
      return Refusal(
          "the render node has no cluster token, and this coordinator "
          "requires one");
    case Verdict::kTokenUnexpected:
      return Refusal(
          "the render node has a cluster token, and this coordinator has "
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
        "the coordinator has no cluster token and this render node has "
        "one: a render node with a token renders only for a coordinator "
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
      verdict.proof = CoordinatorProof(*token, answer->nonce, challenge.nonce);
    }
    return SendVerdict(connection, verdict);
  }
  // The verdict tells the render node why; the refusal stands whether or
  // not it arrives, as a render node that found the tokens differ has
  // already closed its end.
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
      CoordinatorProof(*token, exchange.nonce, exchange.challenge.nonce);
  if (!ext::sodium::EqualsInConstantTime(expected, verdict->proof)) {
    return std::unexpected(Refusal(
        "the coordinator's proof of the cluster token is wrong: it holds "
        "another token"));
  }
  return {};
}

}  // namespace umbra::cluster
