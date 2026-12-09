// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves its coordinator's run. What it does, and the
// messages it exchanges, are in include/umbra/remote/render_node.h. This
// file holds the run's entry points, step 1; the frames' service, steps 2,
// 3, 7 and 8, is src/remote/frame_service.cc, and the feeds, steps 4 to 6
// and the film wait of step 8, are src/remote/frame_feeds.cc.
//
// 1. Wait for the run, open the stage with the feeds of FrameFeeds as its
//    products' passes, timing the load, and join with its identity; wait
//    to be accepted. A stage that does not open, or whose layers cannot be
//    digested, leaves the run instead (kLeave). The first frame announced
//    is the run's frame in progress, synced straight from the load.
// 2. On a thread of its own, the frames: the calling thread hands it each
//    frame announced. It syncs the first frame announced, its feeds
//    prepared, so that the stage's products take theirs as they sync.
//    Then for each frame: check its products against those the sync gave
//    (a mismatch sends kLeave and ends the run), begin its feeds, commit it
//    on the stage, say so with each device's fit, sync the next frame of
//    the run, if any, while the devices render this one, then finish it,
//    which returns once every product has rendered and sent its last film.
//    Then wait for the next frame's announcement, which must be the frame
//    synced. A sync that fails is reported only once its frame is
//    announced, so that it does not cut short the frame rendering.
// 3. Meanwhile, on the calling thread, hand each block received to its
//    product frame's feed, and have a device that waits in another feed,
//    holding nothing, leave it for this one (remote::FeedBoard): an empty
//    block ends its own feed alone, the product folded whole; and a frame
//    announced ends every feed of the frame before, if the devices are
//    still on it. A commit that cannot be sent is the connection's
//    failure, which this thread sees.
// 4. Each feed is a BlockFeed, which asks for nothing itself: FrameFeeds
//    decides, before and after each batch a device takes, whether the
//    passes at hand, received and not yet taken, have fallen below the
//    devices that fit the frame, and asks then, one request at a time: a
//    device's thread decides under the feeds' lock and posts the request,
//    which the Outbox's thread sends, so that no device waits on a send. The
//    feeds of the frame synced ahead, and its partial films' schedules, are
//    made as its products ask for them while it syncs, and replace the
//    frame's as it begins; T runs from its commit.
// 5. Each feed is also its product frame's FilmSchedule. After each batch
//    a device renders, once T, that of the last block received, every
//    product's alike, has passed since the product frame's last
//    partial film, it asks the devices to hand their films over (swap and
//    zero); once the first has, it says a film is due (kFilmReady), once
//    per film. The calling
//    thread receives the coordinator's kFilmSend, and the films' thread
//    then takes what the devices handed over by then, merged
//    (device::PartialFilms), and sends it from the merged planes, where
//    they lie, through the Outbox, so that block requests go out between
//    its chunks; the devices render on meanwhile. T runs again from the
//    take, so the next film may be asked for while this one goes; one
//    handed over meanwhile is said due as soon as this one is out. A
//    device about to wait for passes makes its product frame's film
//    urgent, due at once, before it hands its film over, and again once
//    it has: the take of a film let go in between clears the urgency, yet
//    takes nothing the device hands over after it, which would otherwise
//    stay unsent while the device waits for passes the coordinator keeps
//    until that film comes.
// 6. Once every device has left a product frame, the frame's thread waits
//    for the film in flight, if any, then has what was handed over since,
//    if anything, go the same way, as the product frame's last film.
// 7. Every kHeartbeatInterval of the clock, a thread of its own posts a
//    heartbeat through the Outbox: the frame, and the passes each of its
//    feeds' devices have rendered so far (PassFeed::Rendered).
// 8. Once a frame is finished, the frame's thread waits for the next
//    announcement, then posts the frame's figures (kFigures): the stage's
//    of the frame finished last, each device's by its name, its waits for
//    passes summed with the wait from the finish to the announcement, the
//    feeds' film wait, its peak RSS, and its machine's state over the span
//    from the frame's sync on, a SystemMeter started as the sync starts.
//    A device waiting for passes marks, once its film is handed over, the
//    time films had spent going out so far; as it is given passes, the
//    time they spent since is its film wait. As the run ends (kEnd), the
//    last frame's figures go the same way, and the render node waits for
//    the coordinator to close; a clean leave carries them in its kLeave.

#include "umbra/remote/render_node.h"

#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "frame_feeds.h"
#include "frame_service.h"
#include "outbox.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// A message of the coordinator, received whole, or why there is none.
struct Message {
  // kMessage, or kClosed when the connection closed or failed.
  ReceiveStatus status = ReceiveStatus::kClosed;
  MessageKind kind = MessageKind::kNone;
  // Valid until the next Receive.
  std::span<const std::byte> payload;
};

// The next message on `connection`, waiting as long as it takes.
Message Await(cluster::Connection& connection) {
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

// The run the coordinator sends first on `connection`; how the run ends,
// logged, when it is lost or sends something else.
std::expected<RunMessage, RunEnd> AwaitRun(cluster::Connection& connection) {
  const Message first = Await(connection);
  if (first.status != ReceiveStatus::kMessage ||
      first.kind != MessageKind::kRun) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator before its run");
    return std::unexpected(RunEnd::kCoordinatorLost);
  }
  auto run = ReadRun(first.payload);
  if (!run.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "A malformed run from the coordinator");
    connection.Close();
    return std::unexpected(RunEnd::kFailed);
  }
  return *std::move(run);
}

// Waits for the coordinator on `connection` to accept the render node;
// gives how the run ends when it does not.
std::optional<RunEnd> AwaitAcceptance(cluster::Connection& connection) {
  const Message answer = Await(connection);
  if (answer.status != ReceiveStatus::kMessage) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator before it accepted");
    return RunEnd::kCoordinatorLost;
  }
  if (answer.kind == MessageKind::kRefused) {
    const auto refusal = ReadRefusal(answer.payload);
    UMBRA_LOG_WARNING(kCluster, "The coordinator refused this render node: {}",
                      refusal.has_value() ? refusal->reason : "no reason");
    return RunEnd::kRefused;
  }
  if (answer.kind != MessageKind::kAccepted) {
    connection.Close();
    return RunEnd::kFailed;
  }
  return std::nullopt;
}

// Leaves the run of the coordinator on `connection` before joining it, for
// `reason`, which it warns of: says why (kLeave) and closes the connection.
RunEnd LeaveBeforeJoining(cluster::Connection& connection,
                          const std::string& reason) {
  UMBRA_LOG_WARNING(kCluster, "Cannot take part in the run: {}", reason);
  if (auto sent =
          Send(connection,
               NodeLeave{.reason = reason, .message = {}, .figures = {}});
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the leave not sent: {}", sent.error().message());
  }
  connection.Close();
  return RunEnd::kFailed;
}

// Joins the run `run` of the coordinator of `link`, whose control
// connection is open, as `node`, whose stage, of identity `identity`, took
// `load_time` to open, and waits to be accepted; gives how the run ends
// when it is not.
std::optional<RunEnd> Join(cluster::Link& link, const RenderNode& node,
                           const RunMessage& run,
                           render::StageIdentity identity,
                           std::chrono::nanoseconds load_time) {
  cluster::Connection& connection = *link.control;
  const NodeJoin join{
      .host = node.host,
      .devices = node.devices,
      .identity = std::move(identity),
      .load_time = load_time,
  };
  if (!Send(connection, join).has_value()) {
    return RunEnd::kCoordinatorLost;
  }
  if (const auto refused = AwaitAcceptance(connection)) {
    return refused;
  }
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined the run of {}",
                 link.session, node.host, run.scene);
  return std::nullopt;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
RunEnd ServeRun(cluster::Link& link, const RenderNode& node,
                const StageOpener& open, const Clock& clock,
                std::stop_token leave, const Clock& silence) {
  if (link.control == nullptr) {
    return RunEnd::kCoordinatorLost;
  }
  cluster::Connection& connection = *link.control;
  const auto run = AwaitRun(connection);
  if (!run.has_value()) {
    return run.error();
  }
  // Destroyed after the stage, whose products take their passes from it.
  Outbox outbox(connection);
  FrameFeeds feeds(outbox, clock);
  const auto start = clock();
  auto stage = open(run->scene, run->settings, feeds);
  const auto loaded = clock();
  if (!stage.has_value()) {
    return LeaveBeforeJoining(
        connection,
        std::format("cannot open {}: {}", run->scene, stage.error().message()));
  }
  auto identity = (*stage)->Identity();
  if (!identity.has_value()) {
    return LeaveBeforeJoining(
        connection, std::format("cannot digest the layers of {}: {}",
                                run->scene, identity.error().message()));
  }
  if (const auto refused = Join(
          link, node, *run, *std::move(identity),
          std::chrono::duration_cast<std::chrono::nanoseconds>(loaded - start));
      refused.has_value()) {
    return *refused;
  }
  // Beats while the run is served; stopped before the feeds and the outbox
  // it reads go.
  const std::jthread beating(Beat, std::ref(outbox), std::cref(feeds),
                             std::cref(clock));
  return FrameService(connection, outbox, *run, node, **stage, feeds, silence,
                      std::move(leave))
      .Run();
}

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
