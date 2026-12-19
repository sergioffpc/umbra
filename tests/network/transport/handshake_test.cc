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
//   length and then its bytes.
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
#include <span>
#include <type_traits>

#include "in_memory_transport.h"
#include "umbra/base/core/build.h"
#include "umbra/base/quantity/identity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::quantity::RenderNodeId;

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

// A welcome goes out as kGreetingBytes: the render node's id lies in bytes
// 8 to 11, lowest byte first. The proof's payload is the same bytes.
TEST(GreetingTest, WritesTheRenderNodeIdInBytes8To11) {
  const Greeting welcome{
      .role = kControlRole, .render_node = kRenderNode, .build = SmallBuild()};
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
  const Greeting hello{.role = kControlRole,
                       .render_node = base::quantity::kNoRenderNode,
                       .build = SmallBuild()};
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
  EXPECT_EQ(hello->render_node, base::quantity::kNoRenderNode);
  EXPECT_EQ(hello->build, SmallBuild());
}

// A welcome that gives the id of no render node answers no hello. The
// refusal names the render node id of both greetings.
TEST(GreetingTest, RefusesAWelcomeThatGivesNoId) {
  const Greeting hello{.role = kControlRole,
                       .render_node = base::quantity::kNoRenderNode,
                       .build = SmallBuild()};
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
