// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the guidance of a frame on a render node
// (src/network/service/node_guidance.h): the steps that the coordinator
// node's messages make for the devices, and the kSamples messages that their
// samples become. It checks that:
//
// - An unguided frame renders at once, with no field.
// - A guided frame waits for a round or a field, and a round traces with the
//   last field for a round.
// - A step that renders or stops is the last: later messages change nothing.
// - The samples go in chunks that fit a small message, and the round's last
//   chunk says that it is traced. A part of a round that found no light sends
//   a chunk all the same.
// - A round for a display says so to the devices, and a small image goes in
//   kSmallImage chunks before the round's last kSamples.

#include "node_guidance.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <optional>
#include <thread>
#include <vector>

#include "in_memory_transport.h"
#include "manual_clock.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/network/protocol/chunks.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/outbox.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::network::service {
namespace {

using contract::pass::GuidanceStep;
using contract::pass::LightSample;
using contract::pass::RoundIndex;
using contract::pass::StepCount;
using transport::MessageKind;
using transport::ReceiveStatus;

// What a render node asks of its outbox
// (include/umbra/network/service/outbox.h). The tests give the outbox a clock
// that they never move, since its sends are not watched.
OutboxOptions RenderNodeOptions() {
  return {
      .peer = "the coordinator node",
      .films = OutboxOptions::Films::kBetweenPosts,
      .sends = OutboxOptions::Sends::kUnwatched,
      .at_end = OutboxOptions::AtEnd::kSendsPosted,
  };
}

constexpr base::quantity::FrameIndex kFrame(3);

// How long a test waits for a message, or for a device's step, before it
// fails.
constexpr std::chrono::seconds kPatience{10};

// A light sample, at `across` along X.
LightSample SampleAt(float across) {
  return {
      .position = base::math::Pointf<base::math::World>(across, 0.0F, 0.0F),
      .direction = base::math::Vectorf<base::math::World>(0.0F, 0.0F, 1.0F),
      .light = 1.0F,
      .density = 1.0F,
      .distance = base::quantity::Meters<float>(2.0F),
  };
}

// The sample chunks on `connection`, until the one that ends a round. Fails
// the test when another message comes, or none within kPatience.
std::vector<protocol::SampleChunk> ChunksOn(transport::Connection& connection) {
  std::vector<protocol::SampleChunk> chunks;
  const auto until = std::chrono::steady_clock::now() + kPatience;
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      ADD_FAILURE() << "the connection closed";
      return chunks;
    }
    if (received->status != ReceiveStatus::kMessage) {
      std::this_thread::yield();
      continue;
    }
    EXPECT_EQ(received->kind, MessageKind::kSamples);
    auto chunk = protocol::ReadSamples(received->payload);
    if (!chunk.has_value()) {
      ADD_FAILURE() << chunk.error().message();
      return chunks;
    }
    chunks.push_back(*std::move(chunk));
    if (chunks.back().part == protocol::ChunkPart::kLast) {
      return chunks;
    }
  }
  ADD_FAILURE() << "no last chunk came";
  return chunks;
}

// The next kSmallImage chunk on `connection`. Fails the test, and returns
// none, when another message comes, or none within kPatience.
std::optional<protocol::SmallImageChunk> ImageChunkOn(
    transport::Connection& connection) {
  const auto until = std::chrono::steady_clock::now() + kPatience;
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      ADD_FAILURE() << "the connection closed";
      return std::nullopt;
    }
    if (received->status != ReceiveStatus::kMessage) {
      std::this_thread::yield();
      continue;
    }
    EXPECT_EQ(received->kind, MessageKind::kSmallImage);
    auto chunk = protocol::ReadSmallImage(received->payload);
    if (!chunk.has_value()) {
      ADD_FAILURE() << chunk.error().message();
      return std::nullopt;
    }
    return *std::move(chunk);
  }
  ADD_FAILURE() << "no small image came";
  return std::nullopt;
}

// An unguided frame renders at once, with no field. Asking again gives the
// same step.
TEST(NodeGuidanceTest, AnUnguidedFrameRendersAtOnceWithNoField) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  guidance.Announce(protocol::FrameGuiding::kUnguided);

  const GuidanceStep first = guidance.Await(StepCount(0));
  const GuidanceStep again = guidance.Await(first.number);

  EXPECT_EQ(first.kind, GuidanceStep::Kind::kRender);
  EXPECT_TRUE(first.field.empty());
  EXPECT_EQ(again.kind, GuidanceStep::Kind::kRender);
  EXPECT_EQ(again.number, first.number);
}

// A guided frame's devices wait for the coordinator node. Round 0 traces
// with no field; round 1 with the field for a round that came before it; the
// render with the field for the render.
TEST(NodeGuidanceTest, AGuidedFrameTracesEachRoundWithTheFieldBeforeIt) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  guidance.Announce(protocol::FrameGuiding::kGuided);
  auto first = std::async(std::launch::async,
                          [&guidance] { return guidance.Await(StepCount(0)); });
  ASSERT_EQ(first.wait_for(std::chrono::milliseconds(50)),
            std::future_status::timeout);

  const std::vector<base::quantity::ProductIndex> products{
      base::quantity::ProductIndex(1)};
  guidance.Learn(
      {.frame = kFrame, .round = RoundIndex(0), .products = products});
  ASSERT_EQ(first.wait_for(kPatience), std::future_status::ready);
  const GuidanceStep round0 = first.get();
  guidance.Field({.frame = kFrame,
                  .use = protocol::FieldUse::kLearning,
                  .bytes = {std::byte{1}, std::byte{2}}});
  guidance.Learn(
      {.frame = kFrame, .round = RoundIndex(1), .products = products});
  const GuidanceStep round1 = guidance.Await(round0.number);
  guidance.Field({.frame = kFrame,
                  .use = protocol::FieldUse::kRendering,
                  .bytes = {std::byte{3}}});
  const GuidanceStep render = guidance.Await(round1.number);

  EXPECT_EQ(round0.kind, GuidanceStep::Kind::kTrace);
  EXPECT_EQ(round0.round, RoundIndex(0));
  EXPECT_EQ(std::vector(round0.products.begin(), round0.products.end()),
            products);
  EXPECT_TRUE(round0.field.empty());
  EXPECT_EQ(round0.images, contract::pass::ImageUse::kNone);
  EXPECT_EQ(round1.kind, GuidanceStep::Kind::kTrace);
  EXPECT_EQ(round1.round, RoundIndex(1));
  EXPECT_EQ(std::vector(round1.field.begin(), round1.field.end()),
            (std::vector{std::byte{1}, std::byte{2}}));
  EXPECT_EQ(render.kind, GuidanceStep::Kind::kRender);
  EXPECT_EQ(std::vector(render.field.begin(), render.field.end()),
            std::vector{std::byte{3}});
}

// A late joiner gets the field for the render with no round before it, and
// renders with it.
TEST(NodeGuidanceTest, ALateJoinerRendersWithTheFieldItIsSent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  guidance.Field({.frame = kFrame,
                  .use = protocol::FieldUse::kRendering,
                  .bytes = {std::byte{7}}});

  const GuidanceStep render = guidance.Await(StepCount(0));

  EXPECT_EQ(render.kind, GuidanceStep::Kind::kRender);
  EXPECT_EQ(std::vector(render.field.begin(), render.field.end()),
            std::vector{std::byte{7}});
}

// Stop wakes a device that waits, and is the last step: a field that comes
// after changes nothing.
TEST(NodeGuidanceTest, StopWakesAWaitingDeviceAndIsTheLastStep) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  guidance.Announce(protocol::FrameGuiding::kGuided);
  auto waiting = std::async(
      std::launch::async, [&guidance] { return guidance.Await(StepCount(0)); });

  guidance.Stop();
  ASSERT_EQ(waiting.wait_for(kPatience), std::future_status::ready);
  const GuidanceStep stopped = waiting.get();
  guidance.Field({.frame = kFrame,
                  .use = protocol::FieldUse::kRendering,
                  .bytes = {std::byte{7}}});

  EXPECT_EQ(stopped.kind, GuidanceStep::Kind::kStop);
  EXPECT_EQ(guidance.Await(stopped.number).kind, GuidanceStep::Kind::kStop);
}

// The samples of a round go in chunks of at most kSampleChunkBytes, and a last
// chunk with no samples says that the round is traced, and its passes.
TEST(NodeGuidanceTest, SendsTheSamplesInSmallChunksThenTheRoundsEnd) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  constexpr std::size_t kSamples =
      (2 * protocol::kSampleChunkBytes / protocol::kLightSampleBytes) + 5;
  std::vector<LightSample> samples;
  for (std::size_t index = 0; index < kSamples; ++index) {
    samples.push_back(SampleAt(static_cast<float>(index)));
  }

  guidance.Send(RoundIndex(1), samples, base::quantity::PassCount(2));
  guidance.Traced(RoundIndex(1), base::quantity::PassCount(4));
  const std::vector<protocol::SampleChunk> chunks =
      ChunksOn(*pair.coordinator_node);

  ASSERT_EQ(chunks.size(), 4U);
  std::vector<LightSample> received;
  for (const protocol::SampleChunk& chunk : chunks) {
    EXPECT_EQ(chunk.frame, kFrame);
    EXPECT_EQ(chunk.round, RoundIndex(1));
    EXPECT_LE(chunk.samples.size() * protocol::kLightSampleBytes,
              protocol::kSampleChunkBytes);
    received.insert(received.end(), chunk.samples.begin(), chunk.samples.end());
  }
  EXPECT_EQ(received, samples);
  EXPECT_EQ(chunks.back().part, protocol::ChunkPart::kLast);
  EXPECT_TRUE(chunks.back().samples.empty());
  EXPECT_EQ(chunks.back().traced, base::quantity::PassCount(4));
  EXPECT_EQ(chunks.front().part, protocol::ChunkPart::kMore);
  EXPECT_EQ(chunks.front().traced, base::quantity::PassCount(2));
}

// A part of a round that found no light still sends one chunk, with no
// sample. The coordinator node takes each chunk as a sign that the round
// moves, and holds that a render node hangs when none comes
// (src/coordinator/run/hang_watch.h).
TEST(NodeGuidanceTest, APartWithNoLightSampleStillSendsAChunk) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);

  guidance.Send(RoundIndex(1), {}, base::quantity::PassCount(2));
  guidance.Traced(RoundIndex(1), base::quantity::PassCount(4));
  const std::vector<protocol::SampleChunk> chunks =
      ChunksOn(*pair.coordinator_node);

  ASSERT_EQ(chunks.size(), 2U);
  EXPECT_EQ(chunks.front().part, protocol::ChunkPart::kMore);
  EXPECT_TRUE(chunks.front().samples.empty());
  EXPECT_EQ(chunks.front().traced, base::quantity::PassCount(2));
  EXPECT_EQ(chunks.back().part, protocol::ChunkPart::kLast);
}

// A round for a display says so to the devices that trace it.
TEST(NodeGuidanceTest, ARoundForADisplaySaysSo) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  guidance.Learn({.frame = kFrame,
                  .round = RoundIndex(0),
                  .products = {base::quantity::ProductIndex(0)},
                  .images = contract::pass::ImageUse::kDisplay});

  const GuidanceStep round = guidance.Await(StepCount(0));

  EXPECT_EQ(round.kind, GuidanceStep::Kind::kTrace);
  EXPECT_EQ(round.images, contract::pass::ImageUse::kDisplay);
}

// A small image goes in kSmallImage chunks of at most kSmallImageChunkFloats,
// of its product and round, before the round's last kSamples, which says that
// the round is traced.
TEST(NodeGuidanceTest, SendsASmallImageInSmallChunksBeforeTheRoundsEnd) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  protocol::ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  NodeGuidance guidance(kFrame, outbox);
  std::vector<float> pixels(protocol::kSmallImageChunkFloats + 8);
  for (std::size_t index = 0; index < pixels.size(); ++index) {
    pixels.at(index) = static_cast<float>(index % 64);
  }

  guidance.Show(RoundIndex(1), base::quantity::ProductIndex(2), pixels);
  guidance.Traced(RoundIndex(1), base::quantity::PassCount(4));

  protocol::SmallImageAssembly assembly;
  std::optional<protocol::SmallImageMessage> image;
  std::size_t chunks = 0;
  while (!image.has_value() && chunks < 3) {
    auto chunk = ImageChunkOn(*pair.coordinator_node);
    ASSERT_TRUE(chunk.has_value());
    ++chunks;
    auto added = assembly.Add(*std::move(chunk));
    ASSERT_TRUE(added.has_value()) << added.error().message();
    image = *std::move(added);
  }
  ASSERT_TRUE(image.has_value());
  EXPECT_EQ(chunks, 2U);
  EXPECT_EQ(image->frame, kFrame);
  EXPECT_EQ(image->round, RoundIndex(1));
  EXPECT_EQ(image->product, base::quantity::ProductIndex(2));
  EXPECT_EQ(image->pixels, pixels);
  const std::vector<protocol::SampleChunk> ends =
      ChunksOn(*pair.coordinator_node);
  ASSERT_EQ(ends.size(), 1U);
  EXPECT_EQ(ends.front().part, protocol::ChunkPart::kLast);
}

}  // namespace
}  // namespace umbra::network::service
