// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the board of the render nodes' sampled waits
// (include/umbra/base/machine/live_waits.h): a post puts a render node's
// waits on it, keeps those of the post before and of the first post, and
// forgetting takes the render node off. The board is the process's, so
// each test uses render node ids of its own and forgets them at the end.

#include "umbra/base/machine/live_waits.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"

namespace umbra::base::machine {
namespace {

using std::chrono::nanoseconds;
using Clock = std::chrono::steady_clock;

// The render node of id `id`.
identity::RenderNodeId RenderNode(std::uint32_t id) {
  return identity::RenderNodeId{id};
}

// The waits of render node `render_node` on the board, or none.
std::optional<LiveWaits> WaitsOf(identity::RenderNodeId render_node) {
  for (const LiveWaits& waits : ReadLiveWaits()) {
    if (waits.render_node == render_node) {
      return waits;
    }
  }
  return std::nullopt;
}

// A render node's first post has nothing before it. Its second keeps the
// first as its `before`, and the first stays its `first`. A third moves the
// second into `before`.
TEST(LiveWaitsTest, APostKeepsThePostBeforeAndTheFirst) {
  const Clock::time_point start = Clock::time_point(std::chrono::hours(1));
  const identity::HostName host("render-01");
  PostLiveWaits(RenderNode(911), host,
                {.disk = nanoseconds(10), .network = nanoseconds(1)}, start);
  const std::optional<LiveWaits> once = WaitsOf(RenderNode(911));
  ASSERT_TRUE(once.has_value());
  EXPECT_EQ(once->node, host);
  EXPECT_EQ(once->latest.waits.disk, nanoseconds(10));
  EXPECT_EQ(once->latest.heard, start);
  EXPECT_FALSE(once->before.has_value());

  PostLiveWaits(RenderNode(911), host,
                {.disk = nanoseconds(30), .network = nanoseconds(2)},
                start + std::chrono::seconds(1));
  PostLiveWaits(RenderNode(911), host,
                {.disk = nanoseconds(70), .network = nanoseconds(4)},
                start + std::chrono::seconds(2));
  const std::optional<LiveWaits> thrice = WaitsOf(RenderNode(911));
  ASSERT_TRUE(thrice.has_value());
  EXPECT_EQ(thrice->latest.waits.disk, nanoseconds(70));
  EXPECT_EQ(thrice->latest.waits.network, nanoseconds(4));
  ASSERT_TRUE(thrice->before.has_value());
  EXPECT_EQ(thrice->before->waits.disk, nanoseconds(30));
  EXPECT_EQ(thrice->before->heard, start + std::chrono::seconds(1));
  EXPECT_EQ(thrice->first.disk, nanoseconds(10));
  EXPECT_EQ(thrice->first.network, nanoseconds(1));
  ForgetLiveWaits(RenderNode(911));
}

// A render node whose sampler has no source posts absent waits, which the
// board keeps absent.
TEST(LiveWaitsTest, KeepsTheWaitsOfARenderNodeWithoutASource) {
  PostLiveWaits(RenderNode(912), identity::HostName("render-02"),
                {.disk = std::nullopt, .network = std::nullopt},
                Clock::time_point(std::chrono::hours(1)));
  const std::optional<LiveWaits> waits = WaitsOf(RenderNode(912));
  ASSERT_TRUE(waits.has_value());
  EXPECT_EQ(waits->latest.waits.disk, std::nullopt);
  EXPECT_EQ(waits->latest.waits.network, std::nullopt);
  ForgetLiveWaits(RenderNode(912));
}

// Forgetting takes one render node off the board, and leaves the others.
TEST(LiveWaitsTest, ForgettingTakesOneRenderNodeOff) {
  const Clock::time_point start = Clock::time_point(std::chrono::hours(1));
  PostLiveWaits(RenderNode(913), identity::HostName("render-03"),
                {.disk = nanoseconds(5), .network = std::nullopt}, start);
  PostLiveWaits(RenderNode(914), identity::HostName("render-03"),
                {.disk = nanoseconds(6), .network = std::nullopt}, start);
  ForgetLiveWaits(RenderNode(913));
  EXPECT_FALSE(WaitsOf(RenderNode(913)).has_value());
  EXPECT_TRUE(WaitsOf(RenderNode(914)).has_value());
  ForgetLiveWaits(RenderNode(914));
}

}  // namespace
}  // namespace umbra::base::machine
