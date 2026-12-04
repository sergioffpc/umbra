// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the cluster token (include/umbra/cluster/token.h): how its text
// is checked, and its challenge-response over the transport in memory
// (include/umbra/cluster/in_memory_transport.h). A cluster with a token
// must let in exactly the machines that hold it: the right token joins;
// a wrong one, a token on one end alone, and an answer replayed from an
// earlier connection are refused, each end naming why, so that a person
// knows which machine to fix; and a render node never renders for a
// coordinator that cannot prove it holds the token.
//
// The steps of the exchange (src/cluster/authentication.h) are also run by
// hand over a pair of connections in memory, for what no umbra end would
// send: an answer replayed from another connection, and a coordinator
// whose proof is wrong.

#include "umbra/cluster/token.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "authentication.h"
#include "handshake.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"

namespace umbra::cluster {
namespace {

using core::ErrorCode;

// The coordinator's endpoint, as a render node would know it.
constexpr Endpoint kCoordinator{.address = {10, 0, 0, 1}, .port = 7300};

// A Receive's timeout; the transport in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// The text of the cluster's token.
constexpr std::string_view kTokenText = "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c";

// The text of a token of another cluster.
constexpr std::string_view kOtherTokenText = "d41d8cd98f00b204e9800998ecf8427e";

// The token of `text`, which must be one.
ClusterToken TokenOf(std::string_view text) {
  auto token = ClusterToken::FromText(text);
  EXPECT_TRUE(token.has_value()) << token.error().message();
  return std::move(*token);
}

// The hello of a render node of this umbra.
Greeting ThisHello() {
  return {
      .version = kProtocolVersion,
      .role = ConnectionRole::kControl,
      .session = 0,
      .build = ThisBuild(),
  };
}

// Whether `network`'s coordinator holds no Link to give.
bool HasNoLink(InMemoryNetwork& network) {
  const auto accepted = network.Accept(kNow);
  return accepted.has_value() && !accepted->has_value();
}

// A token is read as written: a file's one line break at its end is not
// part of it, so a token written with `echo` is the one in the variable.
TEST(ClusterTokenTest, ReadsATokenWithoutItsLineBreak) {
  const ClusterToken bare = TokenOf(kTokenText);
  const ClusterToken line = TokenOf(std::string(kTokenText) + "\n");
  const ClusterToken crlf = TokenOf(std::string(kTokenText) + "\r\n");
  EXPECT_EQ(bare.bytes().size(), kTokenText.size());
  EXPECT_TRUE(std::ranges::equal(bare.bytes(), line.bytes()));
  EXPECT_TRUE(std::ranges::equal(bare.bytes(), crlf.bytes()));
}

// A token too short to resist guessing, too long, or holding whitespace or
// a byte that is not printable ASCII is a usage error, which never echoes
// the token.
TEST(ClusterTokenTest, RefusesATokenThatIsNotOne) {
  const std::string too_long(kMaxTokenBytes + 1, 'a');
  const std::string with_space = std::string(kTokenText) + " x";
  const std::string with_control = std::string(kTokenText) + "\t";
  const std::string not_ascii = std::string(kTokenText) + "\xc3\xa9";
  for (const std::string_view text :
       {std::string_view("short-token"), std::string_view(too_long),
        std::string_view(with_space), std::string_view(with_control),
        std::string_view(not_ascii), std::string_view()}) {
    const auto token = ClusterToken::FromText(text);
    ASSERT_FALSE(token.has_value()) << text;
    EXPECT_EQ(token.error().code(), ErrorCode::kInvalidArgument);
    EXPECT_FALSE(token.error().message().contains(kTokenText))
        << token.error().message();
  }
}

// A render node that holds the coordinator's token joins, as every render
// node of an open cluster does.
TEST(ClusterTokenTest, JoinsWithTheRightToken) {
  InMemoryNetwork network(TokenOf(kTokenText));
  const auto render_node =
      network.ConnectHolding(kCoordinator, TokenOf(kTokenText));
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  ASSERT_TRUE(accepted->has_value());
  EXPECT_EQ((*accepted)->session, render_node->session);
}

// Two ends without a token connect as an open cluster always did.
TEST(ClusterTokenTest, JoinsWithoutATokenOnEitherEnd) {
  InMemoryNetwork network;
  const auto render_node = network.ConnectHolding(kCoordinator, std::nullopt);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  EXPECT_FALSE(HasNoLink(network));
}

// A render node of another token is refused on both ends with
// kFailedPrecondition, which no retry changes: its Connect says the two
// tokens differ, and the coordinator warns that the proof is wrong.
TEST(ClusterTokenTest, RefusesAWrongToken) {
  InMemoryNetwork network(TokenOf(kTokenText));
  testing::internal::CaptureStderr();
  const auto render_node =
      network.ConnectHolding(kCoordinator, TokenOf(kOtherTokenText));
  const std::string warning = testing::internal::GetCapturedStderr();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(render_node.error().message().contains("tokens differ"))
      << render_node.error().message();
  EXPECT_TRUE(warning.contains("proof of the cluster token is wrong"))
      << warning;
  EXPECT_FALSE(warning.contains(kTokenText)) << warning;
  EXPECT_TRUE(HasNoLink(network));
}

// A render node without a token is refused by a coordinator that has one;
// the render node says how to set it.
TEST(ClusterTokenTest, RefusesARenderNodeWithoutAToken) {
  InMemoryNetwork network(TokenOf(kTokenText));
  testing::internal::CaptureStderr();
  const auto render_node = network.ConnectHolding(kCoordinator, std::nullopt);
  const std::string warning = testing::internal::GetCapturedStderr();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(render_node.error().message().contains(
      "requires a cluster token and this render node has none"))
      << render_node.error().message();
  EXPECT_TRUE(render_node.error().message().contains("UMBRA_CLUSTER_TOKEN"))
      << render_node.error().message();
  EXPECT_TRUE(warning.contains("the render node has no cluster token"))
      << warning;
  EXPECT_TRUE(HasNoLink(network));
}

// A render node with a token refuses a coordinator without one: it never
// renders for a coordinator that cannot prove it belongs to the cluster.
// The coordinator refuses it too, and says why.
TEST(ClusterTokenTest, RefusesACoordinatorWithoutAToken) {
  InMemoryNetwork network;
  testing::internal::CaptureStderr();
  const auto render_node =
      network.ConnectHolding(kCoordinator, TokenOf(kTokenText));
  const std::string warning = testing::internal::GetCapturedStderr();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(render_node.error().message().contains(
      "the coordinator has no cluster token"))
      << render_node.error().message();
  EXPECT_TRUE(warning.contains("the render node has a cluster token"))
      << warning;
  EXPECT_TRUE(HasNoLink(network));
}

// The coordinator draws a new nonce for each connection, so that an answer
// seen on one connection proves nothing on the next: replayed, it is
// refused as a wrong proof, though it was right where it was sent.
TEST(ClusterTokenTest, RefusesAnAnswerReplayedFromAnotherConnection) {
  const std::optional<ClusterToken> token = TokenOf(kTokenText);
  const Greeting hello = ThisHello();

  // The first connection: the coordinator challenges, the render node
  // answers, and a peer watching the network records the answer.
  ConnectionPair first = MakeConnectionPair();
  const auto first_challenge = SendTokenChallenge(*first.coordinator, token);
  ASSERT_TRUE(first_challenge.has_value());
  ASSERT_TRUE(
      AnswerTokenChallenge(*first.render_node, hello, token, kNow).has_value());
  const auto recorded = AwaitAnswer(*first.coordinator, kNow);
  ASSERT_TRUE(recorded.has_value()) << recorded.error().message();

  // The second connection: the peer, without the token, sends the recorded
  // answer to the coordinator's new challenge.
  ConnectionPair second = MakeConnectionPair();
  const auto second_challenge = SendTokenChallenge(*second.coordinator, token);
  ASSERT_TRUE(second_challenge.has_value());
  EXPECT_NE(second_challenge->nonce, first_challenge->nonce);
  ASSERT_TRUE(AwaitChallenge(*second.render_node, kNow).has_value());
  ASSERT_TRUE(SendAnswer(*second.render_node, *recorded).has_value());
  const auto judged = JudgeTokenAnswer(*second.coordinator, *second_challenge,
                                       hello, token, kNow);
  ASSERT_FALSE(judged.has_value());
  EXPECT_EQ(judged.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(judged.error().message().contains("replayed an old answer"))
      << judged.error().message();
  const auto verdict = AwaitVerdict(*second.render_node, kNow);
  ASSERT_TRUE(verdict.has_value()) << verdict.error().message();
  EXPECT_EQ(verdict->verdict, Verdict::kWrongProof);
}

// A render node checks the coordinator's proof, and refuses a coordinator
// that accepts it without proving it holds the token: one that claims to
// hold a token and does not.
TEST(ClusterTokenTest, RefusesACoordinatorWhoseProofIsWrong) {
  const std::optional<ClusterToken> token = TokenOf(kTokenText);
  ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(
      SendChallenge(*pair.coordinator, {.token = TokenHeld::kYes, .nonce = {}})
          .has_value());
  const auto exchange =
      AnswerTokenChallenge(*pair.render_node, ThisHello(), token, kNow);
  ASSERT_TRUE(exchange.has_value()) << exchange.error().message();
  ASSERT_TRUE(SendVerdict(*pair.coordinator,
                          {.verdict = Verdict::kAccepted, .proof = {}})
                  .has_value());
  const auto verdict =
      AwaitTokenVerdict(*pair.render_node, *exchange, token, kNow);
  ASSERT_FALSE(verdict.has_value());
  EXPECT_EQ(verdict.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(verdict.error().message().contains(
      "the coordinator's proof of the cluster token is wrong"))
      << verdict.error().message();
}

// The render node's proof covers its hello, the identity it claimed: the
// coordinator refuses a proof made for another hello, as of another build.
TEST(ClusterTokenTest, RefusesAProofOfAnotherHello) {
  const std::optional<ClusterToken> token = TokenOf(kTokenText);
  Greeting other = ThisHello();
  other.build.commit = "0123456789abcdef0123456789abcdef01234567";
  ConnectionPair pair = MakeConnectionPair();
  const auto challenge = SendTokenChallenge(*pair.coordinator, token);
  ASSERT_TRUE(challenge.has_value());
  ASSERT_TRUE(
      AnswerTokenChallenge(*pair.render_node, other, token, kNow).has_value());
  const auto judged =
      JudgeTokenAnswer(*pair.coordinator, *challenge, ThisHello(), token, kNow);
  ASSERT_FALSE(judged.has_value());
  EXPECT_EQ(judged.error().code(), ErrorCode::kFailedPrecondition);
}

}  // namespace
}  // namespace umbra::cluster
