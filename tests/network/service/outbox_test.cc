// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the outbox, through which a render node sends its messages
// (src/network/service/outbox.h). It checks two properties:
//
// - A post never waits for the network. The outbox's own thread sends what is
//   posted, in order. So a device that asks for passes between two batches goes
//   on at once.
// - No small message waits for a whole film. A film goes as a header and
//   chunks, and what is posted meanwhile goes between two of them.

#include "outbox.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <thread>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::network::service {
namespace {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// The product frame of product number `product` of frame `frame`.
protocol::ProductFrame ProductFrameOf(std::uint32_t frame,
                                      std::uint32_t product) {
  return {
      .frame = base::quantity::FrameIndex(frame),
      .product = base::quantity::ProductIndex(product),
  };
}

// The batch of the passes from `first` up to, and not including, `end`.
contract::film::PassBatch BatchOf(std::uint32_t first, std::uint32_t end) {
  return {
      .first = base::quantity::PassIndex(first),
      .end = base::quantity::PassIndex(end),
  };
}

// How long a test waits for a message from the outbox's thread before the
// test fails. It is far longer than a send in memory takes.
constexpr std::chrono::seconds kPatience{10};

// Lists the kinds of the next `count` messages on `connection`, in order.
// It waits up to kPatience in all, and lists fewer when they do not come.
// A connection in memory never waits, so the function asks it again until
// then.
std::vector<MessageKind> KindsOn(transport::Connection& connection,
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
bool IsQuiet(transport::Connection& connection) {
  const auto received = connection.Receive(std::chrono::milliseconds(0));
  return received.has_value() && received->status != ReceiveStatus::kMessage;
}

// Posts a heartbeat on `outbox`.
void PostHeartbeat(Outbox& outbox) {
  outbox.Post([](transport::Connection& connection) {
    return connection.Send(MessageKind::kHeartbeat, {});
  });
}

// Posts a block request on `outbox`.
void PostRequest(Outbox& outbox) {
  outbox.Post([](transport::Connection& connection) {
    return protocol::Send(
        connection,
        protocol::PassRequest{.frame = base::quantity::FrameIndex(0)});
  });
}

// The outbox sends what is posted, in order, when no film is going out. A
// heartbeat and a block request arrive in the order of their posts.
TEST(OutboxTest, SendsWhatIsPostedWhenNoFilmIsGoingOut) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  PostHeartbeat(outbox);
  PostRequest(outbox);
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest}));
}

// Every message posted goes out on the outbox's thread, not the poster's.
// A device posts its block requests from its own thread, between two
// batches. A post that sent on that thread would leave the device waiting
// on a stalled connection. The test checks that the send runs on a thread
// other than the test's.
TEST(OutboxTest, SendsWhatIsPostedOnAThreadOtherThanThePosters) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  std::promise<std::thread::id> sender;
  std::future<std::thread::id> sent_on = sender.get_future();
  outbox.Post([&sender](transport::Connection& connection) {
    sender.set_value(std::this_thread::get_id());
    return protocol::Send(
        connection,
        protocol::PassRequest{.frame = base::quantity::FrameIndex(0)});
  });
  ASSERT_EQ(sent_on.wait_for(kPatience), std::future_status::ready);
  EXPECT_NE(sent_on.get(), std::this_thread::get_id());
}

// A send that stalls holds the outbox's thread only. A send stalls, for
// example, on a connection whose peer reads nothing. The next post returns
// at once, and its message goes out after the stalled one.
TEST(OutboxTest, APostReturnsWhileASendStalls) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  Outbox outbox(*pair.render_node);
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  outbox.Post([released](transport::Connection& connection) {
    released.wait();
    return connection.Send(MessageKind::kHeartbeat, {});
  });
  PostRequest(outbox);
  EXPECT_TRUE(IsQuiet(*pair.coordinator_node));
  release.set_value();
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest}));
}

// Heartbeats and block requests go out between a film's chunks, not
// behind the whole film. The film holds three chunks. A heartbeat and a
// block request posted after the header go out before the first chunk. A
// heartbeat posted after the second chunk goes out before the third.
TEST(OutboxTest, HeartbeatsAndBlockRequestsCrossBetweenAFilmsChunks) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  // Enough floats for three chunks.
  std::vector<float> color(3 * protocol::kFilmChunkBytes / sizeof(float), 0.5F);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = color,
       .channels = base::quantity::ChannelCount(4)},
  };
  const contract::film::ZonePasses ranges(
      {.first = base::quantity::ImageTileIndex(0),
       .end = base::quantity::ImageTileIndex(1)},
      contract::film::PassRanges{BatchOf(0, 1)});
  Outbox outbox(*pair.render_node);
  outbox.Begin(protocol::FilmSender(ProductFrameOf(0, 0), ranges, {}, planes));

  // The header goes out, then a heartbeat and a block request posted
  // meanwhile, then the first chunk.
  auto sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_FALSE(*sent);
  PostHeartbeat(outbox);
  PostRequest(outbox);
  sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_FALSE(*sent);
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 4),
            (std::vector<MessageKind>{
                MessageKind::kFilmHeader, MessageKind::kHeartbeat,
                MessageKind::kBlockRequest, MessageKind::kFilmChunk}));

  // A heartbeat goes out between the second and third chunks. Another
  // heartbeat is posted once the film is out.
  ASSERT_TRUE(outbox.SendNext().has_value());
  PostHeartbeat(outbox);
  sent = outbox.SendNext();
  ASSERT_TRUE(sent.has_value());
  EXPECT_TRUE(*sent);
  PostHeartbeat(outbox);
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 4),
            (std::vector<MessageKind>{
                MessageKind::kFilmChunk, MessageKind::kHeartbeat,
                MessageKind::kFilmChunk, MessageKind::kHeartbeat}));
}

// SendFilm sends a film whole, as its header and its chunks. A film of 5
// depth floats fits one chunk, so a header and one chunk go out.
TEST(OutboxTest, SendsAFilmAsItsHeaderAndChunks) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  std::vector<float> depth(5, 1.0F);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kDepth,
       .pixels = depth,
       .channels = base::quantity::ChannelCount(1)},
  };
  Outbox outbox(*pair.render_node);
  ASSERT_TRUE(outbox
                  .SendFilm(protocol::FilmSender(
                      ProductFrameOf(1, 0),
                      contract::film::ZonePasses(
                          {.first = base::quantity::ImageTileIndex(0),
                           .end = base::quantity::ImageTileIndex(1)},
                          contract::film::PassRanges{BatchOf(0, 2)}),
                      {}, planes))
                  .has_value());
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kFilmHeader,
                                      MessageKind::kFilmChunk}));
}

// What is posted goes out even when the outbox is destroyed right after.
// A render node posts its leave last, just before its run ends. Here a
// heartbeat and a block request still arrive after the outbox is gone.
TEST(OutboxTest, SendsWhatIsPostedBeforeItIsDestroyed) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  {
    Outbox outbox(*pair.render_node);
    PostHeartbeat(outbox);
    PostRequest(outbox);
  }
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kBlockRequest}));
}

}  // namespace
}  // namespace umbra::network::service
