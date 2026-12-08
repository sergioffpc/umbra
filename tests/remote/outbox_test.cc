// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a render node sends on its one connection
// (src/remote/outbox.h): a partial film goes out as its header and chunks,
// and the small messages posted while it does, heartbeats and block
// requests, go out between two of its chunks, not behind the whole film.

#include "outbox.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// The kinds of every message waiting on `connection`, in order.
std::vector<MessageKind> KindsOn(cluster::Connection& connection) {
  std::vector<MessageKind> kinds;
  while (true) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() || received->status != ReceiveStatus::kMessage) {
      return kinds;
    }
    kinds.push_back(received->kind);
  }
}

// Posts a heartbeat on `outbox`.
std::expected<void, core::Error> PostHeartbeat(Outbox& outbox) {
  return outbox.Post([](cluster::Connection& connection) {
    return connection.Send(MessageKind::kHeartbeat, {});
  });
}

TEST(OutboxTest, SendsAMessageAtOnceWhenNoFilmIsGoingOut) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  ASSERT_TRUE(PostHeartbeat(outbox).has_value());
  EXPECT_EQ(KindsOn(*pair.coordinator),
            std::vector<MessageKind>{MessageKind::kHeartbeat});
}

TEST(OutboxTest, HeartbeatsAndBlockRequestsCrossBetweenAFilmsChunks) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  // Three chunks' worth of floats.
  std::vector<float> color(3 * kFilmChunkBytes / sizeof(float), 0.5F);
  const std::vector<device::FilmVar> planes{
      {.source = device::VarSource::kColor, .pixels = color, .channels = 4},
  };
  const device::PassRanges ranges{{.first = 0, .end = 1}};
  Outbox outbox(*pair.render_node);
  outbox.Begin(FilmSender({.frame = 0, .product = 0}, ranges, {}, planes));

  // The header, then a heartbeat and a block request posted meanwhile,
  // then the next chunk.
  auto sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_FALSE(*sent);
  ASSERT_TRUE(PostHeartbeat(outbox).has_value());
  ASSERT_TRUE(outbox
                  .Post([](cluster::Connection& connection) {
                    return Send(connection, PassRequest{.frame = 0});
                  })
                  .has_value());
  EXPECT_EQ(KindsOn(*pair.coordinator),
            std::vector<MessageKind>{MessageKind::kFilmHeader});
  sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_FALSE(*sent);
  EXPECT_EQ(KindsOn(*pair.coordinator),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest,
                                      MessageKind::kFilmChunk}));

  // A heartbeat between the second and third chunks, and none waiting
  // once the film is out.
  ASSERT_TRUE(outbox.SendNext().has_value());
  ASSERT_TRUE(PostHeartbeat(outbox).has_value());
  sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_TRUE(*sent);
  EXPECT_EQ(KindsOn(*pair.coordinator),
            (std::vector<MessageKind>{MessageKind::kFilmChunk,
                                      MessageKind::kHeartbeat,
                                      MessageKind::kFilmChunk}));
  ASSERT_TRUE(PostHeartbeat(outbox).has_value());
  EXPECT_EQ(KindsOn(*pair.coordinator),
            std::vector<MessageKind>{MessageKind::kHeartbeat});
}

TEST(OutboxTest, SendsAFilmAsItsHeaderAndChunks) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  std::vector<float> depth(5, 1.0F);
  const std::vector<device::FilmVar> planes{
      {.source = device::VarSource::kDepth, .pixels = depth, .channels = 1},
  };
  Outbox outbox(*pair.render_node);
  ASSERT_TRUE(outbox
                  .SendFilm(FilmSender({.frame = 1, .product = 0},
                                       {{.first = 0, .end = 2}}, {}, planes))
                  .has_value());
  EXPECT_EQ(KindsOn(*pair.coordinator),
            (std::vector<MessageKind>{MessageKind::kFilmHeader,
                                      MessageKind::kFilmChunk}));
}

}  // namespace
}  // namespace umbra::remote
