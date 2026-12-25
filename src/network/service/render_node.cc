// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves its coordinator node's run, step by step.
// include/umbra/network/service/render_node.h says what the render node does,
// and why. The run takes eight steps, in three files:
//
// - this file holds the start of the run, step 1;
// - src/network/service/frame_service.cc serves the frames, steps 2, 3, 7 and
//   8;
// - src/network/service/frame_feeds.cc holds the feeds, steps 4 to 6, and the
//   film wait and aside wait of step 8.
//
// These threads take part. The names in quotes are those that Linux shows
// (include/umbra/base/thread/thread_setup.h):
//
//   thread           what it does                               steps
//   calling thread   receives the messages                      1, 3–5
//   "frame"          takes the frames one after another         2, 6, 8
//   "device-0", ...  drive a device each, and see what is due   4, 5
//   "outbox"         sends the small messages                   all
//   "films"          sends the partial films                    5
//   "heartbeat"      posts a heartbeat every second             7
//
// 1. Join the run:
//    a. Wait for the run (kRun), and start the heartbeat of step 7.
//    b. Open the stage and time it. Its products take their passes from
//       FrameFeeds. If the stage does not open, or a layer cannot be read, say
//       so straight on the connection (kBye) and end.
//    c. Say that the render node is ready, with the stage identity (kReady),
//       and wait to be accepted.
// 2. Go through the frames, on the frame's thread:
//    a. Wait for the first frame announced, which is the run's frame in
//       progress. Prepare its feeds and sync it. The stage's products take
//       their feeds as they sync.
//    b. Compare the frame's products with those that the sync gave. If they
//       differ, leave (kBye).
//    c. Begin the frame's feeds, and commit the frame on the devices. Say so,
//       with each device's fit (kCommitted).
//    d. Sync the run's next frame, if any, while the devices render this one.
//       If that sync fails, keep the error until the next frame is announced,
//       so that this frame still ends.
//    e. Finish the frame. The finish returns once every product has rendered
//       and has sent its last partial film.
//    f. Wait for the next frame's announcement. It must be the frame synced. Go
//       back to step 2b.
// 3. Meanwhile, on the calling thread, hand each block received to its product
//    frame's feed. Then wake the devices that wait in the other feeds, so that
//    they can go on to this one (contract::pass::FeedBoard).
//    a. An empty block ends its own feed alone: the coordinator node holds
//       every pass of that product.
//    b. The announcement of the next frame ends every feed of the frame before,
//       if devices are still on it.
// 4. Ask for passes. A device looks before and after each take, and the calling
//    thread after each block. A request is due when the passes at hand,
//    received and not yet taken, are fewer than the devices that fit the frame,
//    and no other request is on its way. The outbox's thread sends it. T, the
//    time between two films, starts as the frame is committed.
// 5. Send the partial films. Every product uses the same T, that of the last
//    block received.
//    a. After each batch, the device looks at the clock. Once T has passed
//       since the product frame's last film was taken, it asks all the devices
//       to hand their films over.
//    b. Once the first device has handed over, say that a film is ready
//       (kFilmReady), once per film.
//    c. The calling thread receives the grant (kFilmSend).
//    d. The films' thread merges what the devices have handed over by then
//       (contract::pass::PartialFilms), and T starts again. It sends the film
//       from the merged planes where they lie, through the Outbox. The devices
//       render on.
//    e. If a device handed its film over while this one went, and T has passed
//       or a device waits, the next film is ready at once.
//    f. A device that is about to wait for passes makes its product frame's
//       film urgent, due whatever T says. It does so twice, before it hands its
//       film over and after. A film may be taken in between. That film clears
//       the urgency, and holds nothing of this device. Without the second time,
//       the device's passes would stay on the render node. The device would
//       wait for passes that the coordinator node hands out, or an end that it
//       declares, only once it has them.
// 6. Once every device has left a product frame, the frame's thread waits for
//    the film on its way, if any. What was handed over since goes the same way,
//    as the product frame's last film.
// 7. Beat. Every kHeartbeatInterval of the clock, the heartbeat's thread posts
//    a heartbeat. Until the render node is ready, it holds only the time that
//    the process waited on files. From then on, it also holds the frame, the
//    passes that the devices have finished of each product, and each device's
//    live figures. The same figures go on the process's board, for the render
//    node's own progress (include/umbra/base/machine/live_devices.h).
// 8. Send the figures of a frame once it is over (kFigures). The frame's thread
//    posts them once the next frame is announced, or once the run ends (kEnd).
//    A render node that is asked to leave sends them in its kBye. They hold:
//    - the stage's figures of the frame;
//    - each device's figures. Its waits also count the time from the frame's
//      finish to the announcement;
//    - the film wait and the aside wait (src/network/service/film_waits.h);
//    - the memory of the process, and the machine's state from the start of the
//      frame's sync.
//
// After the run's end, the calling thread waits for the coordinator node to
// close the connection. The coordinator node does so once it has read the last
// figures.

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
  if (auto sent = protocol::Send(connection,
                                 protocol::NodeBye{
                                     .cause = protocol::LeaveCause::kProblem,
                                     .reason = reason,
                                     .message = {},
                                     .figures = {},
                                 });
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
