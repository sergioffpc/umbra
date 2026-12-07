// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the handshake over the transport in memory (see
// include/umbra/cluster/in_memory_transport.h, and the handshake in
// include/umbra/cluster/transport.h). Two ends of a protocol must agree on
// it before either reads the other's messages, and two builds of umbra may
// lay its messages out differently, or compute a sample pass differently;
// so a cluster runs one build, and the protocol has no version of its own
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md,
// docs/adr/0057-the-protocol-has-no-version-of-its-own.md). Each greeting
// carries its sender's build, its version and its commit; both ends check
// it, and two builds refuse each other with an error that names both, so
// that a person knows which machine to upgrade.
//
// The transport in memory runs both ends' handshake in one call, from one
// thread, so these tests are deterministic. The failures of a peer that
// closes or sends garbage need a socket, and are in tcp_transport_test.cc.

#include "umbra/cluster/in_memory_transport.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"

namespace umbra::cluster {
namespace {

using core::ErrorCode;

// The coordinator's endpoint, as a render node would know it; the transport in
// memory has one coordinator whatever it says.
constexpr Endpoint kCoordinator{.address = {10, 0, 0, 1}, .port = 7300};

// A build other than this umbra's: the same version, built from another
// commit, as of a machine left on a branch's earlier commit.
Build OtherCommit() {
  return {.version = ThisBuild().version,
          .commit = "0123456789abcdef0123456789abcdef01234567"};
}

// A build other than this umbra's, built from the same commit and of
// another version, as of a release tagged on it after the fact.
Build OtherVersion() {
  return {.version = "99.98.97", .commit = ThisBuild().commit};
}

// Whether `text` names both the version and the commit of `build`.
bool NamesBuild(std::string_view text, const Build& build) {
  return text.contains(build.version) && text.contains(build.commit);
}

// A Receive's timeout; the transport in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// Sends a message of `kind` from `sender` and checks that `receiver` receives
// it whole: the same kind and the same bytes, in order.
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

// A render node of this umbra's build is accepted: both ends hold a Link of
// the same session, the first, and its connection carries messages both
// ways. The kinds sent are those it carries in a render.
TEST(InMemoryTransportTest, AcceptsARenderNodeOfItsBuild) {
  InMemoryNetwork network;
  auto render_node = network.Connect(kCoordinator);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  auto accepted = network.Accept(kNow);
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  Link& coordinator = **accepted;

  EXPECT_EQ(render_node->session, 1U);
  EXPECT_EQ(coordinator.session, render_node->session);
  EXPECT_EQ(render_node->peer, kCoordinator);

  ExpectCarried(*render_node->control, *coordinator.control,
                MessageKind::kJoin);
  ExpectCarried(*coordinator.control, *render_node->control,
                MessageKind::kFrame);
  ExpectCarried(*coordinator.control, *render_node->control, MessageKind::kRun);
  ExpectCarried(*render_node->control, *coordinator.control,
                MessageKind::kFilmChunk);
}

// The coordinator gives each render node the next session id, counting up from
// 1, so that no two render nodes share one.
TEST(InMemoryTransportTest, GivesEachRenderNodeItsOwnSession) {
  InMemoryNetwork network;
  const auto first = network.Connect(kCoordinator);
  const auto second = network.Connect(kCoordinator);
  ASSERT_TRUE(first.has_value()) << first.error().message();
  ASSERT_TRUE(second.has_value()) << second.error().message();
  EXPECT_EQ(first->session, 1U);
  EXPECT_EQ(second->session, 2U);
}

// A refusal costs the coordinator one render node, not its listening: a render
// node of its build that comes after is accepted, with the first session, as
// the refused one took none.
TEST(InMemoryTransportTest, AcceptsARenderNodeAfterRefusingOne) {
  InMemoryNetwork network;
  testing::internal::CaptureStderr();
  const auto refused = network.ConnectAs(kCoordinator, OtherCommit());
  testing::internal::GetCapturedStderr();
  ASSERT_FALSE(refused.has_value());

  const auto render_node = network.Connect(kCoordinator);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  EXPECT_EQ(render_node->session, 1U);
  const auto accepted = network.Accept(kNow);
  if (!accepted.has_value() || !accepted->has_value()) {
    FAIL() << "the render node's connections were not accepted";
  }
  EXPECT_EQ((*accepted)->session, render_node->session);
}

// A render node of this umbra's build pairs with a coordinator of the same
// build, which is what every other test of this file connects; here both
// builds are named, so that the check compares them rather than finding
// one end's missing.
TEST(InMemoryTransportTest, PairsARenderNodeOfItsBuild) {
  InMemoryNetwork network(ThisBuild());
  const auto render_node = network.ConnectAs(kCoordinator, ThisBuild());
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_TRUE(accepted->has_value());
}

// A render node of another build, built from another commit, is refused on
// both ends, though its version is the coordinator's: its passes might not
// be the coordinator's passes. Its Connect fails with kFailedPrecondition,
// since trying again changes nothing, naming both builds, the
// coordinator's from its welcome; the coordinator gives no Link for it, and
// warns, naming both.
TEST(InMemoryTransportTest, RefusesARenderNodeOfAnotherBuild) {
  InMemoryNetwork network;
  testing::internal::CaptureStderr();
  const auto render_node = network.ConnectAs(kCoordinator, OtherCommit());
  const std::string warning = testing::internal::GetCapturedStderr();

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

// A coordinator of another build, of another version from the same commit,
// refuses a render node of this one alike, whichever end is the newer: a
// build is its version and its commit, and either differing makes another
// build.
TEST(InMemoryTransportTest, IsRefusedByACoordinatorOfAnotherBuild) {
  InMemoryNetwork network(OtherVersion());
  testing::internal::CaptureStderr();
  const auto render_node = network.Connect(kCoordinator);
  const std::string warning = testing::internal::GetCapturedStderr();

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

}  // namespace
}  // namespace umbra::cluster
