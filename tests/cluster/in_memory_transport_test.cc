// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the handshake over the transport in memory (see
// include/umbra/cluster/in_memory_transport.h, and the handshake in
// include/umbra/cluster/transport.h). Two ends of a protocol must agree on
// it before either reads the other's messages: a message's kind and its
// payload's layout mean something only to the version that wrote them, so
// a coordinator and a render node of different versions would misread each
// other in silence. The handshake makes that loud and early: each end
// tells its version in its greeting, both check it, and a mismatch fails
// both ends with an error that names both versions, so that a person
// knows which machine to upgrade.
//
// The protocol is internal to a build of umbra, and two builds may compute
// a sample pass differently, so a cluster runs one build
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md): each greeting also
// carries its sender's build, its version and its commit, and two builds
// refuse each other alike, naming both, even when their protocol versions
// agree.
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
#include <cstdint>
#include <format>
#include <optional>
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

// A version other than this umbra's, as of a machine left on an older or a
// newer release. Far from kProtocolVersion, so that neither number's
// digits are part of the other's in an error's text.
constexpr std::uint32_t kOtherVersion = kProtocolVersion + 41;

// A build other than this umbra's that speaks its protocol: the same
// version, built from another commit, as of a machine left on a branch's
// earlier commit.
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

// Whether `text` names protocol version `version`, as "version 42".
bool ContainsVersion(std::string_view text, std::uint32_t version) {
  return text.contains(std::format("version {}", version));
}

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

// A render node of this umbra's version is accepted: both ends hold a Link of
// the same session, the first, and each of its two connections carries
// messages both ways. The kinds sent are those each connection carries in
// a render.
TEST(InMemoryTransportTest, AcceptsARenderNodeOfItsVersion) {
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
  ExpectCarried(*coordinator.data, *render_node->data, MessageKind::kRun);
  ExpectCarried(*render_node->data, *coordinator.data, MessageKind::kFilmChunk);
}

// The coordinator gives each render node the next session id, counting up from
// 1, so that each render node's two connections pair by it and no two render
// nodes share one.
TEST(InMemoryTransportTest, GivesEachRenderNodeItsOwnSession) {
  InMemoryNetwork network;
  const auto first = network.Connect(kCoordinator);
  const auto second = network.Connect(kCoordinator);
  ASSERT_TRUE(first.has_value()) << first.error().message();
  ASSERT_TRUE(second.has_value()) << second.error().message();
  EXPECT_EQ(first->session, 1U);
  EXPECT_EQ(second->session, 2U);
}

// A render node of another version is refused on both ends. The render node's
// Connect fails with kFailedPrecondition, since trying again changes
// nothing, naming its version and the
// coordinator's, which the coordinator's welcome told it. The coordinator
// gives no Link for it, and warns, naming both versions too.
TEST(InMemoryTransportTest, RefusesARenderNodeOfAnotherVersion) {
  InMemoryNetwork network;
  testing::internal::CaptureStderr();
  const auto render_node = network.ConnectSpeaking(kCoordinator, kOtherVersion);
  const std::string warning = testing::internal::GetCapturedStderr();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  const std::string_view error = render_node.error().message();
  EXPECT_TRUE(ContainsVersion(error, kOtherVersion)) << error;
  EXPECT_TRUE(ContainsVersion(error, kProtocolVersion)) << error;

  EXPECT_TRUE(ContainsVersion(warning, kOtherVersion)) << warning;
  EXPECT_TRUE(ContainsVersion(warning, kProtocolVersion)) << warning;
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_FALSE(accepted->has_value());
}

// A coordinator of another version refuses a render node of this one alike: the
// check does not depend on which end is the newer.
TEST(InMemoryTransportTest, IsRefusedByACoordinatorOfAnotherVersion) {
  InMemoryNetwork network(kOtherVersion);
  testing::internal::CaptureStderr();
  const auto render_node = network.Connect(kCoordinator);
  const std::string warning = testing::internal::GetCapturedStderr();

  ASSERT_FALSE(render_node.has_value());
  EXPECT_EQ(render_node.error().code(), ErrorCode::kFailedPrecondition);
  const std::string_view error = render_node.error().message();
  EXPECT_TRUE(ContainsVersion(error, kOtherVersion)) << error;
  EXPECT_TRUE(ContainsVersion(error, kProtocolVersion)) << error;
  EXPECT_TRUE(ContainsVersion(warning, kOtherVersion)) << warning;
  EXPECT_TRUE(ContainsVersion(warning, kProtocolVersion)) << warning;
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_FALSE(accepted->has_value());
}

// A refusal costs the coordinator one render node, not its listening: a render
// node of its version that comes after is accepted, with the first session, as
// the refused one took none.
TEST(InMemoryTransportTest, AcceptsARenderNodeAfterRefusingOne) {
  InMemoryNetwork network;
  testing::internal::CaptureStderr();
  const auto refused = network.ConnectSpeaking(kCoordinator, kOtherVersion);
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
  InMemoryNetwork network(kProtocolVersion, ThisBuild());
  const auto render_node =
      network.ConnectSpeaking(kCoordinator, kProtocolVersion, ThisBuild());
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  const auto accepted = network.Accept(kNow);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().message();
  EXPECT_TRUE(accepted->has_value());
}

// A render node of another build, built from another commit, is refused on both
// ends, though its protocol version is the coordinator's: its passes might
// not be the coordinator's passes. Its Connect fails with
// kFailedPrecondition, naming both builds, the coordinator's from its
// welcome; the coordinator gives no Link for it, and warns, naming both.
TEST(InMemoryTransportTest, RefusesARenderNodeOfAnotherBuild) {
  InMemoryNetwork network;
  testing::internal::CaptureStderr();
  const auto render_node =
      network.ConnectSpeaking(kCoordinator, kProtocolVersion, OtherCommit());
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
// refuses a render node of this one alike: a build is its version and its
// commit, and either differing makes another build.
TEST(InMemoryTransportTest, IsRefusedByACoordinatorOfAnotherBuild) {
  InMemoryNetwork network(kProtocolVersion, OtherVersion());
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
