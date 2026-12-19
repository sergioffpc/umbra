// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the bytes of a greeting (src/network/transport/handshake.h), over a
// pair of connections in memory
// (tests/network/transport/in_memory_transport.h).
//
// A greeting's layout is the same in every build, so that two builds can
// refuse each other (include/umbra/network/transport/message.h). The tests
// pin that layout byte by byte:
//
// - bytes 0 to 3 hold the magic, "UMBR";
// - bytes 4 to 7 hold the role, a little-endian 32-bit number;
// - bytes 8 to 11 hold the render node's id, a little-endian 32-bit number;
// - the build's version and commit follow, each a little-endian 32-bit
//   length and then its bytes;
// - a hello's host follows, a little-endian 32-bit length and then its
//   bytes. A welcome ends at the commit
//   (docs/adr/0077-a-hello-names-the-render-nodes-host.md).
//
// One test checks what the writer sends, and another what the reader makes
// of bytes written by hand. A reader checked only against its own writer
// still passes when both move a field.

#include "handshake.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::identity::HostName;
using base::identity::RenderNodeId;

// A render node's id is no raw number, and a raw number is no id.
static_assert(std::is_same_v<decltype(Greeting::render_node), RenderNodeId>);
static_assert(std::is_same_v<decltype(Link::render_node), RenderNodeId>);
static_assert(!std::is_convertible_v<std::uint32_t, RenderNodeId>);
static_assert(!std::is_convertible_v<RenderNodeId, std::uint32_t>);
// An id takes the four bytes that a greeting gives it.
static_assert(sizeof(RenderNodeId) == 4);

// The timeout of a Receive. The transport in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// An id whose four bytes differ, so that their order shows.
constexpr RenderNodeId kRenderNode{0x04030201};

// A greeting of kControlRole and kRenderNode, of the build "1.2" at commit
// "abc", as its payload's bytes.
constexpr std::array<std::byte, 26> kGreetingBytes = {
    // The magic.
    std::byte{'U'},
    std::byte{'M'},
    std::byte{'B'},
    std::byte{'R'},
    // The role, 1.
    std::byte{0x01},
    std::byte{0x00},
    std::byte{0x00},
    std::byte{0x00},
    // The render node's id, 0x04030201.
    std::byte{0x01},
    std::byte{0x02},
    std::byte{0x03},
    std::byte{0x04},
    // The version: 3 bytes, "1.2".
    std::byte{0x03},
    std::byte{0x00},
    std::byte{0x00},
    std::byte{0x00},
    std::byte{'1'},
    std::byte{'.'},
    std::byte{'2'},
    // The commit: 3 bytes, "abc".
    std::byte{0x03},
    std::byte{0x00},
    std::byte{0x00},
    std::byte{0x00},
    std::byte{'a'},
    std::byte{'b'},
    std::byte{'c'},
};

// The build that kGreetingBytes holds.
base::core::Build SmallBuild() { return {.version = "1.2", .commit = "abc"}; }

// The bytes of `text`, one each.
std::vector<std::byte> BytesOf(std::string_view text) {
  std::vector<std::byte> bytes(text.size());
  std::ranges::transform(text, bytes.begin(), [](char character) {
    return static_cast<std::byte>(character);
  });
  return bytes;
}

// A hello that asks for an id: kGreetingBytes with the id of no render
// node, then `tail`, the bytes after the commit.
std::vector<std::byte> HelloBytes(std::span<const std::byte> tail) {
  std::vector<std::byte> bytes(kGreetingBytes.begin(), kGreetingBytes.end());
  std::ranges::fill(std::span(bytes).subspan(8, 4), std::byte{0x00});
  bytes.insert(bytes.end(), tail.begin(), tail.end());
  return bytes;
}

// A host's field as a hello holds it: the length `length`, a little-endian
// 32-bit number, then the bytes of `name`.
std::vector<std::byte> HostField(std::uint32_t length, std::string_view name) {
  std::vector<std::byte> field = {
      static_cast<std::byte>(length & 0xFFU),
      static_cast<std::byte>((length >> 8U) & 0xFFU),
      static_cast<std::byte>((length >> 16U) & 0xFFU),
      static_cast<std::byte>((length >> 24U) & 0xFFU),
  };
  const std::vector<std::byte> bytes = BytesOf(name);
  field.insert(field.end(), bytes.begin(), bytes.end());
  return field;
}

// The host name that kHostBytes encodes.
constexpr std::string_view kHost = "render-01";

// The field of kHost, written by hand: 9 bytes, "render-01".
constexpr std::array<std::byte, 13> kHostBytes = {
    std::byte{0x09}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
    std::byte{'r'},  std::byte{'e'},  std::byte{'n'},  std::byte{'d'},
    std::byte{'e'},  std::byte{'r'},  std::byte{'-'},  std::byte{'0'},
    std::byte{'1'},
};

// The hello of `host` that asks for an id, of SmallBuild.
Greeting HelloOf(std::string_view host) {
  return {
      .role = kControlRole,
      .render_node = base::identity::kNoRenderNode,
      .build = SmallBuild(),
      .host = HostName(std::string(host)),
  };
}

// What a coordinator node of SmallBuild makes of a hello whose payload is
// `payload`.
std::expected<Greeting, base::core::Error> HelloRead(
    std::span<const std::byte> payload) {
  const ConnectionPair pair = MakeConnectionPair();
  EXPECT_TRUE(pair.render_node->Send(MessageKind::kHello, payload).has_value());
  return AwaitHello(*pair.coordinator_node, SmallBuild(), kNow);
}

// A welcome goes out as kGreetingBytes: the render node's id lies in bytes
// 8 to 11, lowest byte first. The proof's payload is the same bytes.
TEST(GreetingTest, WritesTheRenderNodeIdInBytes8To11) {
  const Greeting welcome{.role = kControlRole,
                         .render_node = kRenderNode,
                         .build = SmallBuild(),
                         .host = {}};
  const ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(
      SendGreeting(*pair.coordinator_node, MessageKind::kWelcome, welcome)
          .has_value());

  const auto received = pair.render_node->Receive(kNow);
  ASSERT_TRUE(received.has_value()) << received.error().message();
  ASSERT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, MessageKind::kWelcome);
  EXPECT_TRUE(std::ranges::equal(received->payload, kGreetingBytes));

  const auto encoded = EncodeGreeting(welcome);
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_TRUE(std::ranges::equal(*encoded, kGreetingBytes));
}

// A render node reads its id from bytes 8 to 11 of the welcome. The welcome
// here is kGreetingBytes, written by hand.
TEST(GreetingTest, ReadsTheRenderNodeIdFromBytes8To11) {
  const Greeting hello = HelloOf(kHost);
  const ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(pair.coordinator_node->Send(MessageKind::kWelcome, kGreetingBytes)
                  .has_value());

  const auto render_node = AwaitWelcome(*pair.render_node, hello, kNow);
  ASSERT_TRUE(render_node.has_value()) << render_node.error().message();
  EXPECT_EQ(*render_node, kRenderNode);
}

// A coordinator node reads a hello's fields from the same bytes. The hello
// here asks for no id: its bytes 8 to 11 are 0.
TEST(GreetingTest, ReadsAHelloThatAsksForAnId) {
  std::array<std::byte, kGreetingBytes.size()> bytes = kGreetingBytes;
  std::ranges::fill(std::span(bytes).subspan(8, 4), std::byte{0x00});
  const ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(pair.render_node->Send(MessageKind::kHello, bytes).has_value());

  const auto hello = AwaitHello(*pair.coordinator_node, SmallBuild(), kNow);
  ASSERT_TRUE(hello.has_value()) << hello.error().message();
  EXPECT_EQ(hello->role, kControlRole);
  EXPECT_EQ(hello->render_node, base::identity::kNoRenderNode);
  EXPECT_EQ(hello->build, SmallBuild());
}

// A hello goes out with the render node's host after the commit: its
// length, then its bytes. The proof's payload is the same bytes.
TEST(GreetingTest, WritesAHellosHostAfterTheCommit) {
  const std::vector<std::byte> expected = HelloBytes(kHostBytes);
  const ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(
      SendGreeting(*pair.render_node, MessageKind::kHello, HelloOf(kHost))
          .has_value());

  const auto received = pair.coordinator_node->Receive(kNow);
  ASSERT_TRUE(received.has_value()) << received.error().message();
  ASSERT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, MessageKind::kHello);
  EXPECT_TRUE(std::ranges::equal(received->payload, expected));

  const auto encoded = EncodeGreeting(HelloOf(kHost));
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_TRUE(std::ranges::equal(*encoded, expected));
}

// A coordinator node reads the host of a hello written by hand.
TEST(GreetingTest, ReadsAHellosHostFromTheBytesAfterTheCommit) {
  const auto hello = HelloRead(HelloBytes(kHostBytes));
  ASSERT_TRUE(hello.has_value()) << hello.error().message();
  EXPECT_EQ(hello->host, HostName(std::string(kHost)));
  EXPECT_EQ(hello->build, SmallBuild());
}

// A greeting that names no host ends at the commit: a welcome, and the
// hello of a build whose hello holds no host. It reads with an empty host.
TEST(GreetingTest, ReadsAGreetingThatEndsAtTheCommitAsOneOfNoHost) {
  const auto hello = HelloRead(HelloBytes({}));
  ASSERT_TRUE(hello.has_value()) << hello.error().message();
  EXPECT_TRUE(hello->host.IsEmpty());

  const auto encoded = EncodeGreeting(HelloOf({}));
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_TRUE(std::ranges::equal(*encoded, HelloBytes({})));
}

// A host has one encoding. A host's field of no bytes says what a greeting
// that ends at the commit says, so the reader refuses it.
TEST(GreetingTest, RefusesAHostOfNoBytes) {
  const auto hello = HelloRead(HelloBytes(HostField(0, "")));
  ASSERT_FALSE(hello.has_value());
  EXPECT_EQ(hello.error().code(), base::core::ErrorCode::kUnavailable);
}

// A host takes at most kMaxHostBytes. The reader takes a host of the limit,
// and refuses one byte more before it reads the host's bytes.
TEST(GreetingTest, RefusesAHelloWhoseHostIsOverItsLimit) {
  const std::string longest(kMaxHostBytes, 'h');
  const auto within = HelloRead(HelloBytes(
      HostField(static_cast<std::uint32_t>(longest.size()), longest)));
  ASSERT_TRUE(within.has_value()) << within.error().message();
  EXPECT_EQ(within->host, HostName(longest));

  const std::string over(kMaxHostBytes + 1, 'h');
  const auto refused = HelloRead(
      HelloBytes(HostField(static_cast<std::uint32_t>(over.size()), over)));
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kUnavailable);
  EXPECT_TRUE(refused.error().message().contains("no umbra hello"))
      << refused.error().message();
}

// The writer refuses the same host, and sends nothing.
TEST(GreetingTest, SendsNoHelloWhoseHostIsOverItsLimit) {
  const ConnectionPair pair = MakeConnectionPair();
  const auto sent = SendGreeting(*pair.render_node, MessageKind::kHello,
                                 HelloOf(std::string(kMaxHostBytes + 1, 'h')));
  ASSERT_FALSE(sent.has_value());
  EXPECT_EQ(sent.error().code(), base::core::ErrorCode::kInvalidArgument);
  const auto received = pair.coordinator_node->Receive(kNow);
  ASSERT_TRUE(received.has_value()) << received.error().message();
  EXPECT_EQ(received->status, ReceiveStatus::kTimedOut);
}

// The largest greeting fits kMaxGreetingBytes exactly: each string of the
// build and the host at its limit. The frame refuses a longer payload.
TEST(GreetingTest, TheLargestGreetingTakesTheMostBytes) {
  const Greeting largest{
      .role = kControlRole,
      .render_node = base::identity::kNoRenderNode,
      .build = {.version = std::string(kMaxBuildFieldBytes, '1'),
                .commit = std::string(kMaxBuildFieldBytes, 'a')},
      .host = HostName(std::string(kMaxHostBytes, 'h')),
  };
  const auto encoded = EncodeGreeting(largest);
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_EQ(encoded->size(), kMaxGreetingBytes);
  EXPECT_EQ(MaxPayload(MessageKind::kHello), kMaxGreetingBytes);

  const ConnectionPair pair = MakeConnectionPair();
  const std::vector<std::byte> over(kMaxGreetingBytes + 1);
  EXPECT_FALSE(pair.render_node->Send(MessageKind::kHello, over).has_value());
}

// A host reaches the log as text. So a host with a byte that is not
// printable ASCII is refused by both the writer and the reader.
TEST(GreetingTest, RefusesAHostThatIsNotPrintable) {
  const std::string name("render\n01");
  EXPECT_FALSE(EncodeGreeting(HelloOf(name)).has_value());
  const auto hello = HelloRead(
      HelloBytes(HostField(static_cast<std::uint32_t>(name.size()), name)));
  EXPECT_FALSE(hello.has_value());
}

// A byte after the host is no part of a greeting.
TEST(GreetingTest, RefusesAByteAfterTheHost) {
  std::vector<std::byte> bytes = HelloBytes(kHostBytes);
  bytes.push_back(std::byte{0x00});
  EXPECT_FALSE(HelloRead(bytes).has_value());
}

// A build whose hello holds no host sends a hello that ends at the commit.
// The coordinator node reads it, refuses it by its build, and names both.
// Its welcome ends at the commit too, which that build reads: the refused
// render node names both builds as well.
TEST(GreetingTest, RefusesAnEarlierBuildsHelloNamingBothBuilds) {
  const base::core::Build later{.version = "1.3", .commit = "def"};
  const ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(
      pair.render_node->Send(MessageKind::kHello, HelloBytes({})).has_value());

  const auto hello = AwaitHello(*pair.coordinator_node, later, kNow);
  ASSERT_FALSE(hello.has_value());
  EXPECT_EQ(hello.error().code(), base::core::ErrorCode::kFailedPrecondition);
  EXPECT_TRUE(hello.error().message().contains("1.2"))
      << hello.error().message();
  EXPECT_TRUE(hello.error().message().contains("1.3"))
      << hello.error().message();

  // The welcome: the magic, the role, the id of no render node, then the
  // build "1.3" at commit "def", and nothing after it.
  std::vector<std::byte> welcome = HelloBytes({});
  welcome.at(18) = std::byte{'3'};
  std::ranges::copy(BytesOf("def"), welcome.begin() + 23);
  const auto received = pair.render_node->Receive(kNow);
  ASSERT_TRUE(received.has_value()) << received.error().message();
  ASSERT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, MessageKind::kWelcome);
  EXPECT_TRUE(std::ranges::equal(received->payload, welcome));
}

// A welcome that gives the id of no render node answers no hello. The
// refusal names the render node id of both greetings.
TEST(GreetingTest, RefusesAWelcomeThatGivesNoId) {
  const Greeting hello = HelloOf({});
  const ConnectionPair pair = MakeConnectionPair();
  ASSERT_TRUE(SendGreeting(*pair.coordinator_node, MessageKind::kWelcome, hello)
                  .has_value());

  const auto render_node = AwaitWelcome(*pair.render_node, hello, kNow);
  ASSERT_FALSE(render_node.has_value());
  EXPECT_TRUE(render_node.error().message().contains("render node id 0"))
      << render_node.error().message();
}

}  // namespace
}  // namespace umbra::network::transport
