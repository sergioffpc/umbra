// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the cluster token (include/umbra/network/transport/token.h). The tests
// check how the token's text is read. They also check the challenge and
// response over the transport in memory
// (tests/network/transport/in_memory_transport.h).
//
// The cluster token is a secret that every machine of a cluster holds. The two
// ends of a connection prove to each other that they hold it, and never send
// it. So a cluster with a token lets in exactly the machines that hold the
// token:
//
// - A render node with the right token joins.
// - Both ends refuse a wrong token, a token on one end alone, and an answer
//   replayed from an earlier connection. Each end says why, so a person knows
//   which machine to fix.
// - A render node never renders for a coordinator node that cannot prove it
//   holds the token.
//
// Some tests run the steps of the exchange by hand
// (src/network/transport/authentication.h), over a pair of connections in
// memory. They send what no end of umbra sends: an answer replayed from another
// connection, and a coordinator node's wrong proof.

#include "umbra/network/transport/token.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "authentication.h"
#include "diagnostics_capture.h"
#include "handshake.h"
#include "in_memory_transport.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Build;
using base::core::ErrorCode;
using base::core::ThisBuild;

// The coordinator node's endpoint, as a render node knows it.
constexpr Endpoint kCoordinatorNode{
    .address = {.octets = {10, 0, 0, 1}},
    .port = base::identity::Port{7300},
};

// The timeout of a Receive. The transport in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// The text of the cluster's token.
constexpr std::string_view kTokenText = "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c";

// The text of a token of another cluster.
constexpr std::string_view kOtherTokenText = "d41d8cd98f00b204e9800998ecf8427e";

// Gives the token of `text`. The text must be a valid token.
ClusterToken TokenOf(std::string_view text) {
  auto token = ClusterToken::FromText(text);
  EXPECT_TRUE(token.has_value()) << token.error().message();
  return std::move(*token);
}

// Gives the hello of a render node of this umbra's build.
Greeting ThisHello() {
  return {
      .role = kControlRole,
      .render_node = base::identity::kNoRenderNode,
      .build = ThisBuild(),
      .host = {},
  };
}

// Whether `network`'s coordinator node holds no Link to give.
bool HasNoLink(InMemoryNetwork& network) {
  const auto accepted = network.Accept(kNow);
  return accepted.has_value() && !accepted->has_value();
}

// A token is read without the one line break at the end of its file. So a
// file that `echo` writes holds the same token as the variable. The token
// alone, with "\n", and with "\r\n" give the same bytes.
TEST(ClusterTokenTest, ReadsATokenWithoutItsLineBreak) {
  const ClusterToken bare = TokenOf(kTokenText);
  const ClusterToken line = TokenOf(std::string(kTokenText) + "\n");
  const ClusterToken crlf = TokenOf(std::string(kTokenText) + "\r\n");
  EXPECT_EQ(bare.bytes().size(), kTokenText.size());
  EXPECT_TRUE(std::ranges::equal(bare.bytes(), line.bytes()));
  EXPECT_TRUE(std::ranges::equal(bare.bytes(), crlf.bytes()));
}

// A text that is not a valid token is a usage error, and the error never
// echoes the token. The cases are a token too short to resist guessing, one
// too long, one with whitespace, one with a byte outside printable ASCII,
// and an empty one.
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

// A render node that holds the coordinator node's token joins, as every render
// node of an open cluster does. The coordinator node's Link has the render
// node's id.
TEST(ClusterTokenTest, JoinsWithTheRightToken) {
  InMemoryNetwork network(TokenOf(kTokenText));
  const auto render_node =
      network.ConnectHolding(kCoordinatorNode, TokenOf(kTokenText));
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  ASSERT_TRUE(accepted->has_value());
  EXPECT_EQ((*accepted)->render_node, render_node->render_node);
}

// Two ends without a token connect, as in any open cluster. The coordinator
// node then holds a Link for the render node.
TEST(ClusterTokenTest, JoinsWithoutATokenOnEitherEnd) {
  InMemoryNetwork network;
  const auto render_node =
      network.ConnectHolding(kCoordinatorNode, std::nullopt);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  EXPECT_FALSE(HasNoLink(network));
}

// Both ends refuse a render node of another token, with kFailedPrecondition,
// since no retry changes it. The render node's Connect says that the two
// tokens differ. The coordinator node warns that the proof is wrong, and the
// warning never shows the token.
TEST(ClusterTokenTest, RefusesAWrongToken) {
  InMemoryNetwork network(TokenOf(kTokenText));
  const base::diagnostic::testing::LogCapture logged;
  const auto render_node =
      network.ConnectHolding(kCoordinatorNode, TokenOf(kOtherTokenText));
  const std::string warning = logged.Text();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(render_node.error().message().contains("tokens differ"))
      << render_node.error().message();
  EXPECT_TRUE(warning.contains("proof of the cluster token is wrong"))
      << warning;
  EXPECT_FALSE(warning.contains(kTokenText)) << warning;
  EXPECT_TRUE(HasNoLink(network));
}

// A coordinator node with a token refuses a render node without one. The render
// node's error says how to set the token. The coordinator node warns that the
// render node has no token.
TEST(ClusterTokenTest, RefusesARenderNodeWithoutAToken) {
  InMemoryNetwork network(TokenOf(kTokenText));
  const base::diagnostic::testing::LogCapture logged;
  const auto render_node =
      network.ConnectHolding(kCoordinatorNode, std::nullopt);
  const std::string warning = logged.Text();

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

// A render node with a token refuses a coordinator node without one. The render
// node never renders for a coordinator node that cannot prove it belongs to the
// cluster. The coordinator node refuses the render node too, and says why.
TEST(ClusterTokenTest, RefusesACoordinatorNodeWithoutAToken) {
  InMemoryNetwork network;
  const base::diagnostic::testing::LogCapture logged;
  const auto render_node =
      network.ConnectHolding(kCoordinatorNode, TokenOf(kTokenText));
  const std::string warning = logged.Text();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(render_node.error().message().contains(
      "the coordinator node has no cluster token"))
      << render_node.error().message();
  EXPECT_TRUE(warning.contains("the render node has a cluster token"))
      << warning;
  EXPECT_TRUE(HasNoLink(network));
}

// An answer seen on one connection proves nothing on the next, since the
// coordinator node draws a new nonce for each connection. A peer records a
// right answer on one connection and replays it on another. The coordinator
// node refuses the replayed answer as a wrong proof.
TEST(ClusterTokenTest, RefusesAnAnswerReplayedFromAnotherConnection) {
  const std::optional<ClusterToken> token = TokenOf(kTokenText);
  const Greeting hello = ThisHello();

  // On the first connection, the coordinator node challenges and the render
  // node answers. A peer that watches the network records the answer.
  ConnectionPair first = MakeConnectionPair();
  const auto first_challenge =
      SendTokenChallenge(*first.coordinator_node, token);
  ASSERT_TRUE(first_challenge.has_value());
  ASSERT_TRUE(
      AnswerTokenChallenge(*first.render_node, hello, token, kNow).has_value());
  const auto recorded = AwaitAnswer(*first.coordinator_node, kNow);
  ASSERT_TRUE(recorded.has_value()) << recorded.error().message();

  // On the second connection, the peer has no token. It sends the recorded
  // answer to the coordinator node's new challenge.
  ConnectionPair second = MakeConnectionPair();
  const auto second_challenge =
      SendTokenChallenge(*second.coordinator_node, token);
  ASSERT_TRUE(second_challenge.has_value());
  EXPECT_NE(second_challenge->nonce, first_challenge->nonce);
  ASSERT_TRUE(AwaitChallenge(*second.render_node, kNow).has_value());
  ASSERT_TRUE(SendAnswer(*second.render_node, *recorded).has_value());
  const auto judged = JudgeTokenAnswer(*second.coordinator_node,
                                       *second_challenge, hello, token, kNow);
  ASSERT_FALSE(judged.has_value());
  EXPECT_EQ(judged.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(judged.error().message().contains("replayed an old answer"))
      << judged.error().message();
  const auto verdict = AwaitVerdict(*second.render_node, kNow);
  ASSERT_TRUE(verdict.has_value()) << verdict.error().message();
  EXPECT_EQ(verdict->verdict, Verdict::kWrongProof);
}

// A render node checks the coordinator node's proof. The coordinator node here
// claims to hold a token, and accepts the render node with an empty proof. The
// render node refuses the coordinator node, since the proof is wrong.
TEST(ClusterTokenTest, RefusesACoordinatorNodeWhoseProofIsWrong) {
  const std::optional<ClusterToken> token = TokenOf(kTokenText);
  ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(SendChallenge(*pair.coordinator_node,
                            {.token = TokenHeld::kYes, .nonce = {}})
                  .has_value());
  const auto exchange =
      AnswerTokenChallenge(*pair.render_node, ThisHello(), token, kNow);
  ASSERT_TRUE(exchange.has_value()) << exchange.error().message();
  ASSERT_TRUE(SendVerdict(*pair.coordinator_node,
                          {.verdict = Verdict::kAccepted, .proof = {}})
                  .has_value());
  const auto verdict =
      AwaitTokenVerdict(*pair.render_node, *exchange, token, kNow);
  ASSERT_FALSE(verdict.has_value());
  EXPECT_EQ(verdict.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(verdict.error().message().contains(
      "the coordinator node's proof of the cluster token is wrong"))
      << verdict.error().message();
}

// The render node's proof covers its hello, the identity that it claims. The
// render node makes a proof for a hello of another commit. The coordinator node
// judges it against this build's hello and refuses it.
TEST(ClusterTokenTest, RefusesAProofOfAnotherHello) {
  const std::optional<ClusterToken> token = TokenOf(kTokenText);
  Greeting other = ThisHello();
  other.build.commit = "0123456789abcdef0123456789abcdef01234567";
  ConnectionPair pair = MakeConnectionPair();
  const auto challenge = SendTokenChallenge(*pair.coordinator_node, token);
  ASSERT_TRUE(challenge.has_value());
  ASSERT_TRUE(
      AnswerTokenChallenge(*pair.render_node, other, token, kNow).has_value());
  const auto judged = JudgeTokenAnswer(*pair.coordinator_node, *challenge,
                                       ThisHello(), token, kNow);
  ASSERT_FALSE(judged.has_value());
  EXPECT_EQ(judged.error().code(), ErrorCode::kFailedPrecondition);
}

}  // namespace
}  // namespace umbra::network::transport
