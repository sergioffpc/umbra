// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the messages of a render node's run as they cross a connection
// (include/umbra/remote/protocol.h): each reads back as it was sent, a
// partial film's planes arrive as one stream of floats in the film's
// order, however its chunks cut them, and a payload of the wrong length is
// refused rather than read as something else.

#include "umbra/remote/protocol.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// The next message on `connection`, which must hold one of `kind`.
std::vector<std::byte> Next(cluster::Connection& connection, MessageKind kind) {
  const auto received = connection.Receive(std::chrono::milliseconds(0));
  EXPECT_TRUE(received.has_value());
  if (!received.has_value()) {
    return {};
  }
  EXPECT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, kind);
  return {received->payload.begin(), received->payload.end()};
}

TEST(ProtocolTest, ARunReadsBackAsSent) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  const RunMessage sent{
      .scene = "/shots/010/scene.usda",
      .settings = "/Render/final",
      .time_codes = {std::nullopt, 1001.0, 1001.5},
      .film_interval = std::chrono::duration<double>(30.0),
      .current_frame = 2,
  };
  ASSERT_TRUE(Send(*pair.coordinator, sent).has_value());

  const auto run = ReadRun(Next(*pair.worker, MessageKind::kRun));
  ASSERT_TRUE(run.has_value()) << run.error().message();
  EXPECT_EQ(run->scene, sent.scene);
  EXPECT_EQ(run->settings, sent.settings);
  EXPECT_EQ(run->time_codes, sent.time_codes);
  EXPECT_EQ(run->film_interval, sent.film_interval);
  EXPECT_EQ(run->current_frame, 2U);
}

TEST(ProtocolTest, AJoinReadsBackWithItsDevicesAndItsIdentity) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.worker,
           NodeJoin{
               .host = "render-02",
               .devices = {{.name = "cpu0",
                            .kind = device::DeviceKind::kCpu,
                            .memory_bytes = 64},
                           {.name = "gpu0",
                            .kind = device::DeviceKind::kGpu,
                            .memory_bytes = 24}},
               .identity =
                   {.layers = {{.identifier = "/shots/a.usda", .sha1 = "aaaa"},
                               {.identifier = "anon:0x1", .sha1 = "bbbb"}},
                    .color_config = {.source = "/ocio/config.ocio",
                                     .sha1 = "cccc"}},
               .load_time = std::chrono::milliseconds(1500),
           })
          .has_value());

  const auto join = ReadJoin(Next(*pair.coordinator, MessageKind::kJoin));
  ASSERT_TRUE(join.has_value()) << join.error().message();
  EXPECT_EQ(join->host, "render-02");
  ASSERT_EQ(join->devices.size(), 2U);
  EXPECT_EQ(join->devices.at(1).name, "gpu0");
  EXPECT_EQ(join->devices.at(1).kind, device::DeviceKind::kGpu);
  EXPECT_EQ(join->devices.at(1).memory_bytes, 24U);
  ASSERT_EQ(join->identity.layers.size(), 2U);
  EXPECT_EQ(join->identity.layers.at(1).identifier, "anon:0x1");
  EXPECT_EQ(join->identity.layers.at(1).sha1, "bbbb");
  EXPECT_EQ(join->identity.color_config.source, "/ocio/config.ocio");
  EXPECT_EQ(join->identity.color_config.sha1, "cccc");
  EXPECT_EQ(join->load_time, std::chrono::milliseconds(1500));
}

TEST(ProtocolTest, AFilmIsAuthorizedForItsProductFrame) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  const ProductFrame product{.frame = 4, .product = 2};
  ASSERT_TRUE(Send(*pair.worker, FilmReady{.product = product}).has_value());
  const auto ready =
      ReadFilmReady(Next(*pair.coordinator, MessageKind::kFilmReady));
  ASSERT_TRUE(ready.has_value()) << ready.error().message();
  EXPECT_EQ(ready->product, product);

  ASSERT_TRUE(
      Send(*pair.coordinator, FilmGrant{.product = product}).has_value());
  const auto grant = ReadFilmGrant(Next(*pair.worker, MessageKind::kFilmSend));
  ASSERT_TRUE(grant.has_value()) << grant.error().message();
  EXPECT_EQ(grant->product, product);
}

TEST(ProtocolTest, AHeartbeatCarriesThePassesFinishedOfEachProductFrame) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.worker, NodeHeartbeat{.frame = 3, .finished = {12, 0, 5}})
          .has_value());
  const auto beat =
      ReadHeartbeat(Next(*pair.coordinator, MessageKind::kHeartbeat));
  ASSERT_TRUE(beat.has_value()) << beat.error().message();
  EXPECT_EQ(beat->frame, 3U);
  EXPECT_EQ(beat->finished, (std::vector<std::uint64_t>{12, 0, 5}));
}

TEST(ProtocolTest, ALeaveCarriesItsReasonAndTheError) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.worker, NodeLeave{.reason = "it failed to render frame 2",
                                   .message = "gpu0: an illegal memory access"})
          .has_value());
  const auto left = ReadLeave(Next(*pair.coordinator, MessageKind::kLeave));
  ASSERT_TRUE(left.has_value()) << left.error().message();
  EXPECT_EQ(left->reason, "it failed to render frame 2");
  EXPECT_EQ(left->message, "gpu0: an illegal memory access");
}

TEST(ProtocolTest, AFilmArrivesAsItsPlanesInOrderAcrossChunks) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  // Two planes, the first longer than a chunk, so that a chunk carries the
  // end of one plane and the start of the next.
  std::vector<float> color((kFilmChunkBytes / sizeof(float)) + 3);
  std::vector<float> depth(5);
  for (std::size_t index = 0; index < color.size(); ++index) {
    color.at(index) = static_cast<float>(index);
  }
  for (std::size_t index = 0; index < depth.size(); ++index) {
    depth.at(index) = -static_cast<float>(index + 1);
  }
  const std::vector<device::FilmVar> planes{
      {.source = device::VarSource::kColor, .pixels = color, .channels = 4},
      {.source = device::VarSource::kDepth, .pixels = depth, .channels = 1},
  };
  const device::PassRanges ranges{{.first = 0, .end = 2},
                                  {.first = 5, .end = 6}};
  const ProductFrame product{.frame = 3, .product = 1};
  ASSERT_TRUE(SendFilm(*pair.worker, product, ranges, planes).has_value());

  const auto head =
      ReadFilmHead(Next(*pair.coordinator, MessageKind::kFilmHeader));
  ASSERT_TRUE(head.has_value()) << head.error().message();
  EXPECT_EQ(head->product, product);
  EXPECT_EQ(head->ranges, ranges);
  EXPECT_EQ(head->floats, color.size() + depth.size());
  std::vector<float> arrived;
  while (arrived.size() < head->floats) {
    const std::vector<std::byte> payload =
        Next(*pair.coordinator, MessageKind::kFilmChunk);
    const auto chunk = ReadFilmChunk(payload);
    ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
    EXPECT_EQ(chunk->product, product);
    EXPECT_LE(chunk->bytes.size(), kFilmChunkBytes);
    std::vector<float> floats(chunk->bytes.size() / sizeof(float));
    std::ranges::copy(chunk->bytes,
                      std::as_writable_bytes(std::span(floats)).begin());
    arrived.insert(arrived.end(), floats.begin(), floats.end());
  }
  std::vector<float> expected = color;
  expected.insert(expected.end(), depth.begin(), depth.end());
  EXPECT_EQ(arrived, expected);
}

TEST(ProtocolTest, RefusesAPayloadOfTheWrongLength) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.coordinator, PassBlock{.product = {.frame = 0, .product = 0},
                                        .passes = {.first = 4, .end = 6}})
          .has_value());
  std::vector<std::byte> payload = Next(*pair.worker, MessageKind::kBlock);
  const auto block = ReadBlock(payload);
  ASSERT_TRUE(block.has_value()) << block.error().message();
  EXPECT_EQ(block->passes.first, 4U);
  EXPECT_EQ(block->passes.end, 6U);

  payload.push_back(std::byte{0});
  const auto longer = ReadBlock(payload);
  ASSERT_FALSE(longer.has_value());
  EXPECT_EQ(longer.error().code(), core::ErrorCode::kInvalidArgument);
  payload.resize(payload.size() - 2);
  EXPECT_FALSE(ReadBlock(payload).has_value());
}

}  // namespace
}  // namespace umbra::remote
