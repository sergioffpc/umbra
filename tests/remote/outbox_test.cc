// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a render node sends on its one connection
// (src/remote/outbox.h): a partial film goes out as its header and chunks,
// and the small messages posted while it does, heartbeats and block
// requests, go out between two of its chunks, not behind the whole film.
// What is posted goes out on the outbox's own thread, so that a device that
// posts a block request between two batches never waits on a send.

#include "outbox.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <thread>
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

// How long a test waits for a message the outbox's thread sends before it
// fails: far longer than a send in memory takes.
constexpr std::chrono::seconds kPatience{10};

// The kinds of the next `count` messages on `connection`, in order, waiting
// for them up to kPatience in all; fewer when they do not come. A
// connection in memory never waits, so it is asked again until then.
std::vector<MessageKind> KindsOn(cluster::Connection& connection,
                                 std::size_t count) {
  const auto until = std::chrono::steady_clock::now() + kPatience;
  std::vector<MessageKind> kinds;
  while (kinds.size() < count && std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return kinds;
    }
    if (received->status == ReceiveStatus::kMessage) {
      kinds.push_back(received->kind);
    } else {
      std::this_thread::yield();
    }
  }
  return kinds;
}

// Whether no message waits on `connection` now.
bool IsQuiet(cluster::Connection& connection) {
  const auto received = connection.Receive(std::chrono::milliseconds(0));
  return received.has_value() && received->status != ReceiveStatus::kMessage;
}

// Posts a heartbeat on `outbox`.
void PostHeartbeat(Outbox& outbox) {
  outbox.Post([](cluster::Connection& connection) {
    return connection.Send(MessageKind::kHeartbeat, {});
  });
}

// Posts a block request on `outbox`.
void PostRequest(Outbox& outbox) {
  outbox.Post([](cluster::Connection& connection) {
    return Send(connection, PassRequest{.frame = 0});
  });
}

TEST(OutboxTest, SendsWhatIsPostedWhenNoFilmIsGoingOut) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  PostHeartbeat(outbox);
  PostRequest(outbox);
  EXPECT_EQ(KindsOn(*pair.coordinator, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest}));
}

// A device posts its block requests from its own thread, between two
// batches: a post that sent on that thread would leave the device waiting
// on a stalled connection, so every message posted goes out on the
// outbox's thread instead.
TEST(OutboxTest, SendsWhatIsPostedOnAThreadOtherThanThePosters) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  std::promise<std::thread::id> sender;
  std::future<std::thread::id> sent_on = sender.get_future();
  outbox.Post([&sender](cluster::Connection& connection) {
    sender.set_value(std::this_thread::get_id());
    return Send(connection, PassRequest{.frame = 0});
  });
  ASSERT_EQ(sent_on.wait_for(kPatience), std::future_status::ready);
  EXPECT_NE(sent_on.get(), std::this_thread::get_id());
}

// A send that stalls, as on a connection whose peer reads nothing, holds
// the outbox's thread only: the next post returns at once, and its message
// goes once the stalled one has.
TEST(OutboxTest, APostReturnsWhileASendStalls) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  outbox.Post([released](cluster::Connection& connection) {
    released.wait();
    return connection.Send(MessageKind::kHeartbeat, {});
  });
  PostRequest(outbox);
  EXPECT_TRUE(IsQuiet(*pair.coordinator));
  release.set_value();
  EXPECT_EQ(KindsOn(*pair.coordinator, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest}));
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
  PostHeartbeat(outbox);
  PostRequest(outbox);
  sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_FALSE(*sent);
  EXPECT_EQ(KindsOn(*pair.coordinator, 4),
            (std::vector<MessageKind>{
                MessageKind::kFilmHeader, MessageKind::kHeartbeat,
                MessageKind::kBlockRequest, MessageKind::kFilmChunk}));

  // A heartbeat between the second and third chunks, and one posted once
  // the film is out.
  ASSERT_TRUE(outbox.SendNext().has_value());
  PostHeartbeat(outbox);
  sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_TRUE(*sent);
  PostHeartbeat(outbox);
  EXPECT_EQ(KindsOn(*pair.coordinator, 4),
            (std::vector<MessageKind>{
                MessageKind::kFilmChunk, MessageKind::kHeartbeat,
                MessageKind::kFilmChunk, MessageKind::kHeartbeat}));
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
  EXPECT_EQ(KindsOn(*pair.coordinator, 2),
            (std::vector<MessageKind>{MessageKind::kFilmHeader,
                                      MessageKind::kFilmChunk}));
}

// What is posted goes out even when the outbox is destroyed right after:
// a render node's leave is posted last, just before its run ends.
TEST(OutboxTest, SendsWhatIsPostedBeforeItIsDestroyed) {
  const cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  {
    Outbox outbox(*pair.render_node);
    PostHeartbeat(outbox);
    PostRequest(outbox);
  }
  EXPECT_EQ(KindsOn(*pair.coordinator, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest}));
}

}  // namespace
}  // namespace umbra::remote
