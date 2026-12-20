// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the handshake over the transport in memory
// (tests/network/transport/in_memory_transport.h).
// include/umbra/network/transport/transport.h owns the handshake.
//
// Two ends of a protocol must agree on it before either reads the other's
// messages. Two builds of umbra may lay out the messages differently. They
// may also compute a sample pass differently. So a cluster runs one build,
// and the protocol has no version of its own
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md,
// docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// Each greeting carries the sender's build: its version and its commit. Both
// ends check the build. Two builds refuse each other with an error that names
// both. So a person knows which machine to upgrade.
//
// The transport in memory runs the handshake of both ends in one call, from
// one thread. So these tests are deterministic. A peer that closes or sends
// garbage needs a socket, so tcp_transport_test.cc tests those failures.
//
// The last test checks the room that SetRoom gives a connection. Over it, a
// test plays a render node that stops reading.

#include "in_memory_transport.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <string>
#include <string_view>

#include "diagnostics_capture.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Build;
using base::core::ErrorCode;
using base::core::ThisBuild;

// The coordinator node's endpoint, as a render node knows it. The transport in
// memory has one coordinator node, whatever the endpoint says.
constexpr Endpoint kCoordinatorNode{
    .address = {.octets = {10, 0, 0, 1}},
    .port = base::identity::Port{7300},
};

// Gives a build other than this umbra's, with the same version and another
// commit. A machine left on an earlier commit of a branch runs such a build.
Build OtherCommit() {
  return {.version = ThisBuild().version,
          .commit = "0123456789abcdef0123456789abcdef01234567"};
}

// Gives a build other than this umbra's, with the same commit and another
// version. A release tagged on the commit later makes such a build.
Build OtherVersion() {
  return {.version = "99.98.97", .commit = ThisBuild().commit};
}

// Whether `text` names both the version and the commit of `build`.
bool NamesBuild(std::string_view text, const Build& build) {
  return text.contains(build.version) && text.contains(build.commit);
}

// The timeout of a Receive. The transport in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// Sends a message of `kind` from `sender`. Checks that `receiver` receives
// the message whole: the same kind and the same bytes, in order.
void ExpectCarried(Connection& sender, Connection& receiver, MessageKind kind) {
  const std::array<std::byte, 5> payload = {
      std::byte{0x00}, std::byte{0x7f}, std::byte{0x80},
      std::byte{0xff}, std::byte{0x2a},
  };
  ASSERT_TRUE(sender.Send(kind, payload).has_value());
  const auto received = receiver.Receive(kNow);
  ASSERT_TRUE(received.has_value()) << received.error().message();
  ASSERT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, kind);
  EXPECT_TRUE(std::ranges::equal(received->payload, payload));
}

// A coordinator node accepts a render node of its own build. Both ends hold a
// Link of the same render node id, the first one, and of the host the hello
// named. The connection carries messages both ways. The test sends the kinds
// of message that a render sends.
TEST(InMemoryTransportTest, AcceptsARenderNodeOfItsBuild) {
  InMemoryNetwork network;
  auto render_node =
      network.Connect(kCoordinatorNode, base::identity::HostName("render-01"));
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  auto accepted = network.Accept(kNow);
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  Link& coordinator_node = **accepted;

  EXPECT_EQ(render_node->render_node, base::identity::RenderNodeId{1});
  EXPECT_EQ(coordinator_node.render_node, render_node->render_node);
  EXPECT_EQ(coordinator_node.host, base::identity::HostName("render-01"));
  EXPECT_EQ(render_node->host, coordinator_node.host);
  EXPECT_EQ(render_node->peer, kCoordinatorNode);

  ExpectCarried(*render_node->control, *coordinator_node.control,
                MessageKind::kReady);
  ExpectCarried(*coordinator_node.control, *render_node->control,
                MessageKind::kFrame);
  ExpectCarried(*coordinator_node.control, *render_node->control,
                MessageKind::kRun);
  ExpectCarried(*render_node->control, *coordinator_node.control,
                MessageKind::kFilmChunk);
}

// The coordinator node gives each render node its own id. Two render nodes
// connect and get the ids 1 and 2.
TEST(InMemoryTransportTest, GivesEachRenderNodeItsOwnId) {
  InMemoryNetwork network;
  const auto first = network.Connect(kCoordinatorNode);
  const auto second = network.Connect(kCoordinatorNode);
  ASSERT_TRUE(first.has_value()) << first.error().message();
  ASSERT_TRUE(second.has_value()) << second.error().message();
  EXPECT_EQ(first->render_node, base::identity::RenderNodeId{1});
  EXPECT_EQ(second->render_node, base::identity::RenderNodeId{2});
}

// A refusal costs the coordinator node one render node, and the coordinator
// node goes on listening. A render node of another commit is refused. The next
// render node, of the coordinator node's build, gets the first id. The
// refused render node took none.
TEST(InMemoryTransportTest, AcceptsARenderNodeAfterRefusingOne) {
  InMemoryNetwork network;
  const base::diagnostic::testing::LogCapture logged;
  const auto refused = network.ConnectAs(kCoordinatorNode, OtherCommit());
  ASSERT_FALSE(refused.has_value());

  const auto render_node = network.Connect(kCoordinatorNode);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  EXPECT_EQ(render_node->render_node, base::identity::RenderNodeId{1});
  const auto accepted = network.Accept(kNow);
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  EXPECT_EQ((*accepted)->render_node, render_node->render_node);
}

// A render node pairs with a coordinator node of the same build. The other
// tests of this file connect such a pair too. Here the test names both builds.
// So the check compares two builds, rather than one end's default.
TEST(InMemoryTransportTest, PairsARenderNodeOfItsBuild) {
  InMemoryNetwork network(ThisBuild());
  const auto render_node = network.ConnectAs(kCoordinatorNode, ThisBuild());
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_TRUE(accepted->has_value());
}

// Both ends refuse a render node of another commit, though its version is
// the coordinator node's. The render node's passes might differ from the
// coordinator node's. The case shows this:
//
// - Connect fails with kFailedPrecondition, since a retry changes nothing.
// - The error names both builds. The coordinator node's build comes from its
//   welcome.
// - The coordinator node gives no Link for the render node.
// - The coordinator node warns, and names both builds.
TEST(InMemoryTransportTest, RefusesARenderNodeOfAnotherBuild) {
  InMemoryNetwork network;
  const base::diagnostic::testing::LogCapture logged;
  const auto render_node = network.ConnectAs(kCoordinatorNode, OtherCommit());
  const std::string warning = logged.Text();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  const std::string_view error = render_node.error().message();
  EXPECT_TRUE(NamesBuild(error, OtherCommit())) << error;
  EXPECT_TRUE(NamesBuild(error, ThisBuild())) << error;

  EXPECT_TRUE(NamesBuild(warning, OtherCommit())) << warning;
  EXPECT_TRUE(NamesBuild(warning, ThisBuild())) << warning;
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_FALSE(accepted->has_value());
}

// A coordinator node of another build refuses a render node of this build
// alike, whichever end is newer. A build is a version and a commit. A
// difference in either one makes another build. Here the coordinator node has
// another version of the same commit.
TEST(InMemoryTransportTest, IsRefusedByACoordinatorNodeOfAnotherBuild) {
  InMemoryNetwork network(OtherVersion());
  const base::diagnostic::testing::LogCapture logged;
  const auto render_node = network.Connect(kCoordinatorNode);
  const std::string warning = logged.Text();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  const std::string_view error = render_node.error().message();
  EXPECT_TRUE(NamesBuild(error, OtherVersion())) << error;
  EXPECT_TRUE(NamesBuild(error, ThisBuild())) << error;
  EXPECT_TRUE(NamesBuild(warning, OtherVersion())) << warning;
  EXPECT_TRUE(NamesBuild(warning, ThisBuild())) << warning;
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_FALSE(accepted->has_value());
}

// A send to a render node that reads nothing waits for room, as over TCP.
// The connection holds one message of no payload. The coordinator node's
// first heartbeat fits, and its second waits. The render node's read of the
// first frees room for the second. A third send waits until the render node
// closes, and then fails.
TEST(InMemoryTransportTest, ASendWaitsForRoomUntilARead) {
  InMemoryNetwork network;
  network.SetRoom(base::quantity::Bytes(std::uint64_t{kFrameHeaderBytes}));
  auto render_node = network.Connect(kCoordinatorNode);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  auto accepted = network.Accept(kNow);
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  Connection& coordinator_node = *(*accepted)->control;
  const auto beat = [&coordinator_node] {
    return coordinator_node.Send(MessageKind::kHeartbeat, {}).has_value();
  };
  ASSERT_TRUE(beat());

  auto second = std::async(std::launch::async, beat);
  constexpr std::chrono::milliseconds kWhile{200};
  EXPECT_EQ(second.wait_for(kWhile), std::future_status::timeout);
  const auto first = render_node->control->Receive(kNow);
  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(first->kind, MessageKind::kHeartbeat);
  EXPECT_TRUE(second.get());

  auto third = std::async(std::launch::async, beat);
  EXPECT_EQ(third.wait_for(kWhile), std::future_status::timeout);
  render_node->control->Close();
  EXPECT_FALSE(third.get());
}

}  // namespace
}  // namespace umbra::network::transport
