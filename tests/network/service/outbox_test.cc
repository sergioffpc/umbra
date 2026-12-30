// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the outbox, through which each end of a connection sends its messages
// (include/umbra/network/service/outbox.h). A render node's outbox sends films
// between what is posted, and sends what is left as it goes. An outbox of the
// coordinator node is watched, and drops what is left. The tests make an
// outbox as each end does, and check these properties:
//
// - A post never waits for the network. The outbox's own thread sends what is
//   posted, in order. So a device that asks for passes between two batches goes
//   on at once.
// - No small message waits for a whole film. A film goes as a header and
//   chunks, and what is posted meanwhile goes between two of them.
// - An outbox says whether what was posted has gone, and waits for it.
// - As it is destroyed, an outbox sends what is left, or drops it, as its
//   options say.
// - A watched outbox closes its connection once the send of a posted message
//   fails, or once one has been waiting to go for more than 5 s with no byte
//   written, and says why. An outbox that is not watched closes nothing.

#include "umbra/network/service/outbox.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "manual_clock.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::service {
namespace {

using ::umbra::base::quantity::PassCount;

using ::umbra::network::protocol::ManualClock;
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

// Whether `connection` is closed, with nothing left to read.
bool IsClosed(transport::Connection& connection) {
  const auto received = connection.Receive(std::chrono::milliseconds(0));
  return !received.has_value() || received->status == ReceiveStatus::kClosed;
}

// What a render node asks of its outbox: films between what is posted, sends
// that are not watched, and what is left sent as the outbox goes.
OutboxOptions RenderNodeOptions() {
  return {
      .peer = "the coordinator node",
      .films = OutboxOptions::Films::kBetweenPosts,
      .sends = OutboxOptions::Sends::kUnwatched,
      .at_end = OutboxOptions::AtEnd::kSendsPosted,
  };
}

// What the coordinator node asks of an outbox: no film, watched sends, and
// what is left dropped as the outbox goes.
OutboxOptions CoordinatorNodeOptions() {
  return {
      .peer = "render node 1 (render-01)",
      .films = OutboxOptions::Films::kNone,
      .sends = OutboxOptions::Sends::kWatched,
      .at_end = OutboxOptions::AtEnd::kDropsPosted,
  };
}

// A message whose send fails for `why`, and touches no connection.
Outbox::Message FailingFor(std::string why) {
  return [why = std::move(why)](transport::Connection& /*connection*/)
             -> std::expected<void, base::core::Error> {
    return std::unexpected(
        base::core::Error(base::core::ErrorCode::kUnavailable, why));
  };
}

// The tests of a connection whose sends stall. The coordinator node's end
// holds at most one heartbeat that the render node has not read, so its next
// send waits for room (tests/network/transport/in_memory_transport.h). The
// tests send from that end.
class StalledOutboxTest : public testing::Test {
 protected:
  void SetUp() override {
    network_.SetRoom(
        base::quantity::Bytes(std::uint64_t{transport::kFrameHeaderBytes}));
    auto connected = network_.Connect(transport::Endpoint{});
    ASSERT_TRUE(connected.has_value()) << connected.error().message();
    reader_ = std::move(*connected);
    auto accepted = network_.Accept(std::chrono::milliseconds(0));
    ASSERT_TRUE(accepted.has_value() && accepted->has_value());
    sender_ = std::move(**accepted);
  }

  // Waits until the sending end has written `bytes` bytes more than `before`,
  // for kPatience at most. Returns whether it has. From then on its send waits
  // for room, and writes nothing more until the other end reads.
  [[nodiscard]] bool HasWritten(base::quantity::Bytes before,
                                std::uint64_t bytes) const {
    const auto until = std::chrono::steady_clock::now() + kPatience;
    while (std::chrono::steady_clock::now() < until) {
      if (sender_.control->figures().sent_bytes.Value() ==
          before.Value() + bytes) {
        return true;
      }
      std::this_thread::yield();
    }
    return false;
  }

  transport::InMemoryNetwork network_;
  // The end that reads nothing, until a test has it read.
  transport::Link reader_;
  // The end whose sends stall.
  transport::Link sender_;
};

// Posts a heartbeat on `outbox`.
void PostHeartbeat(Outbox& outbox) {
  outbox.Post([](transport::Connection& connection) {
    return connection.Send(MessageKind::kHeartbeat, {});
  });
}

// Posts a zone request on `outbox`.
void PostRequest(Outbox& outbox) {
  outbox.Post([](transport::Connection& connection) {
    return protocol::Send(
        connection,
        protocol::ZoneRequest{.frame = base::quantity::FrameIndex(0)});
  });
}

// The outbox sends what is posted, in order, when no film is going out. A
// heartbeat and a zone request arrive in the order of their posts.
TEST(OutboxTest, SendsWhatIsPostedWhenNoFilmIsGoingOut) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  PostHeartbeat(outbox);
  PostRequest(outbox);
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kZoneRequest}));
}

// Every message posted goes out on the outbox's thread, not the poster's.
// A device posts its zone requests from its own thread, between two
// batches. A post that sent on that thread would leave the device waiting
// on a stalled connection. The test checks that the send runs on a thread
// other than the test's.
TEST(OutboxTest, SendsWhatIsPostedOnAThreadOtherThanThePosters) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  std::promise<std::thread::id> sender;
  std::future<std::thread::id> sent_on = sender.get_future();
  outbox.Post([&sender](transport::Connection& connection) {
    sender.set_value(std::this_thread::get_id());
    return protocol::Send(
        connection,
        protocol::ZoneRequest{.frame = base::quantity::FrameIndex(0)});
  });
  ASSERT_EQ(sent_on.wait_for(kPatience), std::future_status::ready);
  EXPECT_NE(sent_on.get(), std::this_thread::get_id());
}

// A send that stalls holds the outbox's thread only. A send stalls, for
// example, on a connection whose peer reads nothing. The next post returns
// at once, and its message goes out after the stalled one.
TEST(OutboxTest, APostReturnsWhileASendStalls) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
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
                                      MessageKind::kZoneRequest}));
}

// Heartbeats and zone requests go out between a film's chunks, not
// behind the whole film. The film holds three chunks. A heartbeat and a
// zone request posted after the header go out before the first chunk. A
// heartbeat posted after the second chunk goes out before the third.
TEST(OutboxTest, HeartbeatsAndZoneRequestsCrossBetweenAFilmsChunks) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  // Enough floats for three chunks: a count and a depth for each pixel of
  // the film's one image tile.
  constexpr std::size_t kPixels =
      3 * protocol::kFilmChunkBytes / (2 * sizeof(float));
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {static_cast<std::int32_t>(kPixels), 1}},
      {static_cast<std::int32_t>(kPixels), 1},
      contract::product::ImageTileOrder::kScanline);
  std::vector<float> counts(kPixels, 1.0F);
  std::vector<float> depth(kPixels, 0.5F);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kDepth,
       .pixels = depth,
       .channels = base::quantity::ChannelCount(1)},
  };
  const contract::film::ZonePasses passes(
      {.first = base::quantity::ImageTileIndex(0),
       .end = base::quantity::ImageTileIndex(1)},
      PassCount(1));
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  outbox.Begin(protocol::FilmSender(ProductFrameOf(0, 0), passes, tiles, counts,
                                    planes));

  // The header goes out, then a heartbeat and a zone request posted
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
                MessageKind::kZoneRequest, MessageKind::kFilmChunk}));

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
// counts and 5 depth floats fits one chunk, so a header and one chunk go out.
TEST(OutboxTest, SendsAFilmAsItsHeaderAndChunks) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {5, 1}},
      contract::product::ImageTileOrder::kScanline);
  std::vector<float> counts(5, 2.0F);
  std::vector<float> depth(5, 1.0F);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kDepth,
       .pixels = depth,
       .channels = base::quantity::ChannelCount(1)},
  };
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  ASSERT_TRUE(outbox
                  .SendFilm(protocol::FilmSender(
                      ProductFrameOf(1, 0),
                      contract::film::ZonePasses(
                          {.first = base::quantity::ImageTileIndex(0),
                           .end = base::quantity::ImageTileIndex(1)},
                          PassCount(2)),
                      tiles, counts, planes))
                  .has_value());
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kFilmHeader,
                                      MessageKind::kFilmChunk}));
}

// What is posted goes out even when the outbox is destroyed right after.
// A render node posts its leave last, just before its run ends. Here a
// heartbeat and a zone request still arrive after the outbox is gone.
TEST(OutboxTest, SendsWhatIsPostedBeforeItIsDestroyed) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  {
    Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
    PostHeartbeat(outbox);
    PostRequest(outbox);
  }
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kZoneRequest}));
}

// As an outbox that drops what is left is destroyed, a message still in its
// queue is not sent. The first message waits in its send, so the second is
// still in the queue as the outbox goes. The second says when it is
// destroyed: the test lets the first one end only then, and the second has
// not run.
TEST(OutboxTest, DropsWhatIsLeftAsItIsDestroyedWhenToldTo) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  std::optional<Outbox> outbox(std::in_place, *pair.coordinator_node, clock,
                               CoordinatorNodeOptions());
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  std::promise<void> started;
  outbox->Post([released, &started](transport::Connection& connection) {
    started.set_value();
    released.wait();
    return connection.Send(MessageKind::kHeartbeat, {});
  });
  ASSERT_EQ(started.get_future().wait_for(kPatience),
            std::future_status::ready);
  std::promise<void> destroyed;
  std::atomic<bool> ran{false};
  // Its deleter runs once the message that holds it is destroyed.
  std::shared_ptr<void> held(nullptr,
                             [&destroyed](void*) { destroyed.set_value(); });
  outbox->Post(
      [held = std::move(held), &ran](transport::Connection& connection) {
        ran = true;
        return connection.Send(MessageKind::kHeartbeat, {});
      });

  std::thread destroyer([&outbox] { outbox.reset(); });
  EXPECT_EQ(destroyed.get_future().wait_for(kPatience),
            std::future_status::ready);
  release.set_value();
  destroyer.join();
  EXPECT_FALSE(ran);
  EXPECT_EQ(KindsOn(*pair.render_node, 1),
            (std::vector<MessageKind>{MessageKind::kHeartbeat}));
  EXPECT_TRUE(IsQuiet(*pair.render_node));
}

// An outbox says whether what was posted has gone. It has while nothing is
// posted. It has not while a send lasts. AwaitSent returns once the send has
// ended.
TEST(OutboxTest, SaysWhetherWhatWasPostedHasGone) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  EXPECT_TRUE(outbox.HasSent());
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  outbox.Post([released](transport::Connection& connection) {
    released.wait();
    return connection.Send(MessageKind::kHeartbeat, {});
  });
  EXPECT_FALSE(outbox.HasSent());
  release.set_value();
  outbox.AwaitSent();
  EXPECT_TRUE(outbox.HasSent());
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 1),
            (std::vector<MessageKind>{MessageKind::kHeartbeat}));
}

// When it is not watched, an outbox whose send fails closes nothing. It gives
// no reason, and the next message posted still goes out.
TEST(OutboxTest, AFailedSendClosesNothingWhenNotWatched) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.render_node, clock, RenderNodeOptions());
  outbox.Post(FailingFor("no route"));
  PostHeartbeat(outbox);
  outbox.AwaitSent();
  EXPECT_TRUE(outbox.WhyClosed().empty());
  EXPECT_EQ(KindsOn(*pair.coordinator_node, 1),
            (std::vector<MessageKind>{MessageKind::kHeartbeat}));
}

// A watched outbox whose send fails closes the connection, and says why. A
// second failure does not replace the first one's reason. A failed send
// counts as sent, so AwaitSent returns.
TEST(OutboxTest, AFailedSendClosesTheConnectionWhenWatched) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.coordinator_node, clock, CoordinatorNodeOptions());
  EXPECT_TRUE(outbox.WhyClosed().empty());
  outbox.Post(FailingFor("no route"));
  outbox.Post(FailingFor("no cable"));
  outbox.AwaitSent();
  EXPECT_EQ(outbox.WhyClosed(), "a send to it failed: no route");
  EXPECT_TRUE(IsClosed(*pair.render_node));
}

// A watched outbox with nothing posted leaves its connection open, however
// long nothing is written. A message posted after a minute still goes out.
TEST(OutboxTest, AWatchedOutboxWithNothingPostedLeavesItsConnectionOpen) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  Outbox outbox(*pair.coordinator_node, clock, CoordinatorNodeOptions());
  PostHeartbeat(outbox);
  outbox.AwaitSent();
  outbox.Watch();
  time.Advance(std::chrono::seconds(60));
  outbox.Watch();
  EXPECT_TRUE(outbox.WhyClosed().empty());
  PostHeartbeat(outbox);
  EXPECT_EQ(KindsOn(*pair.render_node, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kHeartbeat}));
}

// A watched outbox closes its connection once a posted message has been
// waiting to go for more than 5 s with no byte written. The first heartbeat
// fills the connection's room, and the second waits in its send. At 5 s the
// outbox still waits. Just after, it closes the connection, and says why. The
// stalled send then ends, so AwaitSent returns. The other end reads the one
// heartbeat that left, and finds the connection closed.
TEST_F(StalledOutboxTest, AWatchedOutboxClosesAConnectionWhoseSendDoesNotMove) {
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  const base::quantity::Bytes before = sender_.control->figures().sent_bytes;
  Outbox outbox(*sender_.control, clock, CoordinatorNodeOptions());
  PostHeartbeat(outbox);
  PostHeartbeat(outbox);
  ASSERT_TRUE(HasWritten(before, transport::kFrameHeaderBytes));
  EXPECT_FALSE(outbox.HasSent());

  outbox.Watch();
  time.Advance(protocol::kSilence);
  outbox.Watch();
  EXPECT_TRUE(outbox.WhyClosed().empty());
  time.Advance(std::chrono::milliseconds(1));
  outbox.Watch();
  EXPECT_EQ(outbox.WhyClosed(), "a send to it made no progress for 5 s");
  // A watch that closed nothing would leave the send waiting. The close ends
  // it then, so that the test fails instead of hanging.
  sender_.control->Close();
  outbox.AwaitSent();
  EXPECT_TRUE(outbox.HasSent());
  EXPECT_EQ(KindsOn(*reader_.control, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat}));
}

// When it is not watched, an outbox whose send does not move leaves it as it
// is: after more than 5 s, Watch closes nothing, and gives no reason. Once the
// other end reads, both heartbeats arrive.
TEST_F(StalledOutboxTest, ASendThatDoesNotMoveStaysWhenNotWatched) {
  ManualClock time;
  const protocol::Clock clock = time.AsClock();
  const base::quantity::Bytes before = sender_.control->figures().sent_bytes;
  Outbox outbox(*sender_.control, clock, RenderNodeOptions());
  PostHeartbeat(outbox);
  PostHeartbeat(outbox);
  ASSERT_TRUE(HasWritten(before, transport::kFrameHeaderBytes));
  outbox.Watch();
  time.Advance(protocol::kSilence + std::chrono::milliseconds(1));
  outbox.Watch();
  EXPECT_TRUE(outbox.WhyClosed().empty());
  EXPECT_FALSE(outbox.HasSent());
  EXPECT_EQ(KindsOn(*reader_.control, 2),
            (std::vector<MessageKind>{MessageKind::kHeartbeat,
                                      MessageKind::kHeartbeat}));
}

}  // namespace
}  // namespace umbra::network::service
