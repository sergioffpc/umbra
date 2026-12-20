// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves its coordinator node's run. What the render node
// does, and the messages it exchanges, are in
// include/umbra/network/service/render_node.h. The run takes eight steps, split
// over three files:
//
// - this file holds the run's entry points, step 1;
// - src/network/service/frame_service.cc serves the frames, steps 2, 3, 7 and
//   8;
// - src/network/service/frame_feeds.cc holds the feeds, steps 4 to 6 and the
//   film wait of step 8.
//
// 1. Wait for the run, and start the beat of step 7. Open the stage, with
//    the feeds of FrameFeeds as its products' passes, and time the load.
//    Join with the stage identity, and wait to be accepted. A stage that
//    does not open, or whose layers cannot be digested, leaves the run
//    instead (kBye). The first frame announced is the run's frame in
//    progress, which syncs straight from the load.
// 2. Go through the frames on a thread of their own, the frame's thread.
//    The calling thread hands it each frame announced.
//    a. Prepare the feeds of the first frame announced, and sync it. The
//       stage's products take their feeds as they sync.
//    b. Check the frame's products against those the sync gave. A mismatch
//       sends kBye and ends the run.
//    c. Begin the frame's feeds, and commit the frame on the stage. Say so,
//       with each device's fit.
//    d. Sync the run's next frame, if any, while the devices render this
//       one.
//    e. Finish the frame. The finish returns once every product has
//       rendered and sent its last partial film.
//    f. Wait for the next frame's announcement. The frame announced must be
//       the frame synced. Go back to step 2b.
//    A sync that fails is reported only once its frame is announced. So the
//    failure does not cut short the frame that renders.
// 3. Meanwhile, on the calling thread, hand each block received to its
//    product frame's feed. A device that waits in another feed, holding
//    nothing, then leaves that feed for this one (contract::pass::FeedBoard).
//    a. An empty block ends its own feed alone: the product is folded
//       whole.
//    b. A frame announced ends every feed of the frame before, if the
//       devices are still on it.
//    c. A commit that cannot be sent is the connection's failure, which
//       this thread sees.
// 4. Ask for passes. Each feed is a BlockFeed, which asks for nothing
//    itself. FrameFeeds decides before and after each batch a device takes.
//    It asks when the passes at hand have fallen below the devices that fit
//    the frame. The passes at hand are those received and not yet taken.
//    FrameFeeds sends one request at a time. A device's thread decides under
//    the feeds' lock and posts the request. The Outbox's thread sends it, so
//    that no device waits on a send. The frame synced ahead gets its feeds,
//    and its partial films' schedules, as its products ask for them during
//    the sync. They replace the current frame's as the frame begins. T runs
//    from the frame's commit.
// 5. Send the partial films. Each feed is also its product frame's
//    FilmSchedule. Every product uses the same T, that of the last block
//    received.
//    a. After each batch a device renders, the feed checks the time. Once T
//       has passed since the product frame's last partial film, the feed
//       asks the devices to hand their device films over (swap and zero).
//    b. Once the first device has handed over, the feed says a partial film
//       is due (kFilmReady), once per partial film.
//    c. The calling thread receives the coordinator node's grant (kFilmSend).
//    d. The films' thread takes what the devices handed over by then,
//       merged (contract::pass::PartialFilms). It sends the merge from the
//       merged planes, where they lie, through the Outbox. So block requests go
//       out between its chunks. The devices render on meanwhile.
//    e. T runs again as the films' thread takes up the grant. So the next
//       partial film may be asked for while this one goes out. A device film
//       handed over meanwhile is said due as soon as this partial film is out.
//    A device about to wait for passes makes its product frame's partial
//    film urgent, due at once. It does so before it hands its device film
//    over, and again once it has. A partial film granted in between clears
//    the urgency, yet takes nothing the device hands over after it. Without
//    the second time, that device film would stay unsent. The device would
//    wait for passes that the coordinator node keeps until the partial film
//    comes.
// 6. Once every device has left a product frame, the frame's thread waits
//    for the partial film in flight, if any. Then what was handed over
//    since, if anything, goes the same way, as the product frame's last
//    partial film.
// 7. Beat, from the run on. Every kHeartbeatInterval of the clock, a thread
//    of its own posts a heartbeat through the Outbox. Until the render node
//    is ready, the heartbeat holds nothing of a frame, a pass or a
//    device. From then on it holds the frame, the passes the devices of
//    each feed have rendered so far (PassFeed::Rendered), and each device's
//    live figures. The same figures go on the process's board, for the
//    render node's own progress.
// 8. Send the figures. Once a frame is finished, the frame's thread waits
//    for the next announcement. Then it posts the frame's figures
//    (kFigures):
//    - the stage's figures of the frame finished last;
//    - each device's figures, by its name. Its waits for passes add the
//      wait from the finish to the announcement;
//    - the feeds' film wait and aside wait;
//    - the peak RSS;
//    - the machine's state over the span from the frame's sync on. A
//      SystemMeter starts as the sync starts.
//    Both waits work by marks. A device waiting for passes marks, once its
//    device film is handed over, the time partial films had spent going out
//    so far. As the device is given passes, the time they spent going out
//    since is its film wait. It is its aside wait instead when the device
//    stepped aside (src/network/service/film_waits.h). As the run ends
//    (kEnd), the last frame's figures go the same way. The render node then
//    waits for the coordinator node to close. A clean leave carries the figures
//    in its kBye.

#include "umbra/network/service/render_node.h"

#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "frame_feeds.h"
#include "frame_service.h"
#include "outbox.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"  // IWYU pragma: keep, for the formatter.
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {
namespace {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// A message of the coordinator node, received whole, or why there is none.
struct Message {
  // kMessage, or kClosed when the connection closed or failed.
  ReceiveStatus status = ReceiveStatus::kClosed;
  // The message's kind; kNone when there is no message.
  MessageKind kind = MessageKind::kNone;
  // Valid until the next Receive.
  std::span<const std::byte> payload;
};

// The next message on `connection`. Waits as long as it takes.
Message Await(transport::Connection& connection) {
  while (true) {
    const auto received = connection.Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return {};
    }
    if (received->status == ReceiveStatus::kMessage) {
      return {
          .status = ReceiveStatus::kMessage,
          .kind = received->kind,
          .payload = received->payload,
      };
    }
    std::this_thread::yield();
  }
}

// The run the coordinator node sends first on `connection`. Gives how the run
// ends, and logs it, when the coordinator node is lost or sends something else.
std::expected<protocol::RunMessage, RunEnd> AwaitRun(
    transport::Connection& connection) {
  const Message first = Await(connection);
  if (first.status != ReceiveStatus::kMessage ||
      first.kind != MessageKind::kRun) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator node before its run");
    return std::unexpected(RunEnd::kCoordinatorNodeLost);
  }
  auto run = protocol::ReadRun(first.payload);
  if (!run.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "A malformed run from the coordinator node");
    connection.Close();
    return std::unexpected(RunEnd::kFailed);
  }
  return *std::move(run);
}

// Waits for the coordinator node on `connection` to accept the render node.
// Gives how the run ends when the coordinator node does not accept it.
std::optional<RunEnd> AwaitAcceptance(transport::Connection& connection) {
  const Message answer = Await(connection);
  if (answer.status != ReceiveStatus::kMessage) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator node before it accepted");
    return RunEnd::kCoordinatorNodeLost;
  }
  if (answer.kind == MessageKind::kRefused) {
    const auto refusal = protocol::ReadRefusal(answer.payload);
    UMBRA_LOG_WARNING(kCluster,
                      "The coordinator node refused this render node: {}",
                      refusal.has_value() ? refusal->reason : "no reason");
    return RunEnd::kRefused;
  }
  if (answer.kind != MessageKind::kAccepted) {
    connection.Close();
    return RunEnd::kFailed;
  }
  return std::nullopt;
}

// Leaves the run of the coordinator node on `connection` before joining it, for
// `reason`. Warns of the reason, says it (kBye), and closes the
// connection.
RunEnd LeaveBeforeJoining(transport::Connection& connection,
                          const std::string& reason) {
  UMBRA_LOG_WARNING(kCluster, "Cannot take part in the run: {}", reason);
  if (auto sent = protocol::Send(
          connection,
          protocol::NodeBye{.reason = reason, .message = {}, .figures = {}});
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the leave not sent: {}", sent.error().message());
  }
  connection.Close();
  return RunEnd::kFailed;
}

// A stage that opened, and what its join says of it.
struct OpenedStage {
  // The stage the caller opened, which renders the run's frames.
  std::unique_ptr<NodeStage> stage;
  // The digest of each layer the stage used, which kReady carries.
  contract::provenance::StageIdentity identity;
  // How long the stage took to open, by the run's clock.
  std::chrono::nanoseconds load_time{};
};

// Opens the stage of `run` with `open`, its products' passes taken from
// `feeds`, and digests its layers. `clock` times the load. Gives why the
// render node cannot take part in the run when either fails.
std::expected<OpenedStage, std::string> OpenStage(
    const StageOpener& open, const protocol::RunMessage& run, FrameFeeds& feeds,
    const protocol::Clock& clock) {
  const auto start = clock();
  auto stage = open(run.scene, run.settings, feeds);
  const auto loaded = clock();
  if (!stage.has_value()) {
    return std::unexpected(
        std::format("cannot open {}: {}", run.scene, stage.error().message()));
  }
  auto identity = (*stage)->Identity();
  if (!identity.has_value()) {
    return std::unexpected(std::format("cannot digest the layers of {}: {}",
                                       run.scene, identity.error().message()));
  }
  return OpenedStage{
      .stage = *std::move(stage),
      .identity = *std::move(identity),
      .load_time =
          std::chrono::duration_cast<std::chrono::nanoseconds>(loaded - start),
  };
}

// Joins the run `run` of the coordinator node of `link`, as the render node
// of `sources`, with `opened`, and waits to be accepted. The link's control
// connection is open. kReady goes out through `outbox`, after every
// heartbeat posted before it. From then on, the heartbeats of `sources` hold
// the stage's frames and devices. Gives how the run ends when the render
// node is not accepted.
std::optional<RunEnd> Join(transport::Link& link, Outbox& outbox,
                           const protocol::RunMessage& run, OpenedStage& opened,
                           BeatSources& sources) UMBRA_EXCLUDES(sources.ready) {
  transport::Connection& connection = *link.control;
  {
    const std::scoped_lock lock(sources.ready);
    outbox.Post([ready = protocol::NodeReady{
                     .devices = sources.node->devices,
                     .identity = std::move(opened.identity),
                     .load_time = opened.load_time,
                 }](transport::Connection& sending) {
      return protocol::Send(sending, ready);
    });
    sources.stage = opened.stage.get();
  }
  // A kReady not sent leaves the connection closed, which the wait finds.
  if (const auto refused = AwaitAcceptance(connection)) {
    return refused;
  }
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined the run of {}",
                 link.render_node, link.host, run.scene);
  return std::nullopt;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
RunEnd ServeRun(transport::Link& link, const RenderNode& node,
                const StageOpener& open, const protocol::Clock& clock,
                std::stop_token leave, const protocol::Clock& silence) {
  if (link.control == nullptr) {
    return RunEnd::kCoordinatorNodeLost;
  }
  transport::Connection& connection = *link.control;
  const auto run = AwaitRun(connection);
  if (!run.has_value()) {
    return run.error();
  }
  // Destroyed after the stage, whose products take their passes from it.
  Outbox outbox(connection);
  FrameFeeds feeds(outbox, clock);
  std::expected<OpenedStage, std::string> opened;
  // Beats from the run on, while the stage opens too. The beat stops before
  // the stage, the feeds and the outbox it reads are destroyed.
  BeatSources sources{
      .feeds = &feeds,
      .ready = {},
      .stage = nullptr,
      .node = &node,
      .host = &link.host,
  };
  const std::jthread beating(Beat, std::ref(outbox), std::cref(sources),
                             std::cref(clock));
  opened = OpenStage(open, *run, feeds, clock);
  if (!opened.has_value()) {
    return LeaveBeforeJoining(connection, opened.error());
  }
  if (const auto refused = Join(link, outbox, *run, *opened, sources);
      refused.has_value()) {
    return *refused;
  }
  return FrameService(connection, outbox, *run, node, *opened->stage, feeds,
                      silence, std::move(leave))
      .Run();
}

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
