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
//    a. Wait for the run (kRun), and start the heartbeat of step 7. The
//       coordinator node's own heartbeats start with the run too. So from here
//       on, the render node judges its silence.
//    b. Compare the run's kind of device with the render node's. If they
//       differ, say so (kBye) and end. Nothing is open yet.
//    c. Open the stage and time it. Its products take their passes from
//       FrameFeeds. If the stage does not open, or a layer cannot be read, say
//       so straight on the connection (kBye) and end.
//    d. Have the devices compile their programs. Meanwhile each heartbeat says
//       how long they have been at it.
//    e. Say that the render node is ready, with the stage identity and the
//       compile's time (kReady), and wait to be accepted.
//    A request to stop is looked at in each wait, and as soon as the stage is
//    open and the programs are compiled. The render node then leaves at once
//    (kBye).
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
// 3. Meanwhile, on the calling thread, hand each zone received to its product
//    frame's feed. Then wake the devices that wait in the other feeds, so that
//    they can go on to this one (contract::pass::FeedBoard).
//    a. An empty zone ends its own feed alone: the coordinator node holds
//       every pass of that product.
//    b. The announcement of the next frame ends every feed of the frame before,
//       if devices are still on it.
// 4. Ask for passes. A device looks before and after each take, and the calling
//    thread after each zone. A request is due when the passes at hand,
//    received and not yet taken, are fewer than the devices that fit the frame,
//    and no other request is on its way. The outbox's thread sends it. T, the
//    time between two films, starts as the frame is committed.
// 5. Send the partial films. Every product uses the same T, that of the last
//    zone received.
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
// After the run's end, or after a leave, the calling thread waits for the
// coordinator node to close the connection. The coordinator node does so once
// it has read the last figures, or the leave.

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
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "frame_feeds.h"
#include "frame_service.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"  // IWYU pragma: keep, for the formatter.
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/outbox.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {
namespace {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// Why a render node leaves the run before it has joined it.
struct EarlyLeave {
  // Whether it was asked to leave, has a problem, or is of the other kind.
  protocol::LeaveCause cause = protocol::LeaveCause::kProblem;
  // Why, in words. Both the log and the kBye give it.
  std::string reason;
};

// The leave of a render node whose process is asked to stop.
EarlyLeave AskedToStop() {
  return {
      .cause = protocol::LeaveCause::kAsked,
      .reason = std::string(kAskedToStop),
  };
}

// Whether the devices of `node` are of the kind that `run` renders on. If not,
// gives the leave of the render node, whose reason names both kinds.
std::expected<void, EarlyLeave> CheckKind(const protocol::RunMessage& run,
                                          const RenderNode& node) {
  const contract::metric::DeviceKind kind = node.kind();
  if (run.kind == kind) {
    return {};
  }
  return std::unexpected(EarlyLeave{
      .cause = protocol::LeaveCause::kOtherKind,
      .reason = std::format("the run renders on {} devices, and this render "
                            "node has {} devices",
                            contract::metric::DeviceKindLabel(run.kind),
                            contract::metric::DeviceKindLabel(kind)),
  });
}

// Logs that the render node leaves the run before joining it, as `leave` says.
// Warns when it has a problem, and logs at info otherwise. Gives how the run
// ends.
RunEnd LogEarlyLeave(const EarlyLeave& leave) {
  switch (leave.cause) {
    case protocol::LeaveCause::kAsked:
      UMBRA_LOG_INFO(kCluster, "Leaving the run: {}", leave.reason);
      return RunEnd::kLeft;
    case protocol::LeaveCause::kOtherKind:
      UMBRA_LOG_INFO(kCluster, "Taking no part in the run: {}", leave.reason);
      return RunEnd::kOtherKind;
    case protocol::LeaveCause::kProblem:
      break;
  }
  UMBRA_LOG_WARNING(kCluster, "Cannot take part in the run: {}", leave.reason);
  return RunEnd::kFailed;
}

// Leaves the run of the coordinator node on `connection` before joining it, as
// `leave` says:
// 1. Logs why (LogEarlyLeave).
// 2. Says why (kBye).
// 3. Waits for the coordinator node to close the connection.
// Gives how the run ends.
RunEnd LeaveBeforeJoining(transport::Connection& connection,
                          const EarlyLeave& leave) {
  const RunEnd ended = LogEarlyLeave(leave);
  if (auto sent = protocol::Send(connection,
                                 protocol::NodeBye{
                                     .cause = leave.cause,
                                     .reason = leave.reason,
                                     .message = {},
                                     .figures = {},
                                 });
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the leave not sent: {}", sent.error().message());
  }
  AwaitCoordinatorNodeClose(connection);
  return ended;
}

// The next message on `connection` that is no heartbeat. Its payload is valid
// until the next Receive. The wait ends without a message in three cases. Each
// is logged, and gives how the run ends:
// - the connection closes or fails;
// - `leave` is requested. The render node has then left;
// - the coordinator node is silent for too long, as `silence` measures it. A
//   null `silence` judges none.
// `before` says what the render node waits for, in the log.
std::expected<transport::Received, RunEnd> Await(
    transport::Connection& connection, const std::stop_token& leave,
    protocol::SilenceWatch* UMBRA_NULLABLE silence, std::string_view before) {
  while (true) {
    const auto received = connection.Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      UMBRA_LOG_WARNING(kCluster, "Lost the coordinator node before {}",
                        before);
      return std::unexpected(RunEnd::kCoordinatorNodeLost);
    }
    if (leave.stop_requested()) {
      return std::unexpected(LeaveBeforeJoining(connection, AskedToStop()));
    }
    if (silence != nullptr &&
        IsSilent(connection, received->status, *silence)) {
      return std::unexpected(RunEnd::kCoordinatorNodeLost);
    }
    if (received->status == ReceiveStatus::kMessage &&
        received->kind != MessageKind::kHeartbeat) {
      return *received;
    }
    std::this_thread::yield();
  }
}

// The run the coordinator node sends first on `connection`. Leaves once `leave`
// is requested. Gives how the run ends, and logs it, when the render node
// leaves, or when the coordinator node is lost or sends something else. A run
// may end before it needs the render node, which the coordinator node says with
// kEnd.
//
// The coordinator node sends nothing before the run, so its silence says
// nothing yet.
std::expected<protocol::RunMessage, RunEnd> AwaitRun(
    transport::Connection& connection, const std::stop_token& leave) {
  const auto first = Await(connection, leave, nullptr, "its run");
  if (!first.has_value()) {
    return std::unexpected(first.error());
  }
  if (first->kind == MessageKind::kEnd) {
    return std::unexpected(RunEnd::kRunEnded);
  }
  if (first->kind != MessageKind::kRun) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator node before its run");
    return std::unexpected(RunEnd::kCoordinatorNodeLost);
  }
  auto run = protocol::ReadRun(first->payload);
  if (!run.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "A malformed run from the coordinator node");
    connection.Close();
    return std::unexpected(RunEnd::kFailed);
  }
  return *std::move(run);
}

// Waits for the coordinator node on `connection` to accept the render node.
// Leaves once `leave` is requested. Gives how the run ends when the render node
// leaves, when the run ends first, or when the coordinator node does not accept
// it. `silence` measures the coordinator node's silence.
std::optional<RunEnd> AwaitAcceptance(transport::Connection& connection,
                                      const std::stop_token& leave,
                                      protocol::SilenceWatch& silence) {
  const auto answer = Await(connection, leave, &silence, "it accepted");
  if (!answer.has_value()) {
    return answer.error();
  }
  if (answer->kind == MessageKind::kRefused) {
    const auto refusal = protocol::ReadRefusal(answer->payload);
    UMBRA_LOG_WARNING(kCluster,
                      "The coordinator node refused this render node: {}",
                      refusal.has_value() ? refusal->reason : "no reason");
    return RunEnd::kRefused;
  }
  if (answer->kind == MessageKind::kEnd) {
    return RunEnd::kRunEnded;
  }
  if (answer->kind != MessageKind::kAccepted) {
    connection.Close();
    return RunEnd::kFailed;
  }
  return std::nullopt;
}

// A stage that opened, and what its join says of it.
struct OpenedStage {
  // The stage the caller opened, which renders the run's frames.
  std::unique_ptr<NodeStage> stage;
  // The digest of each layer the stage used, which kReady carries.
  contract::provenance::StageIdentity identity;
  // How long the stage took to open, by the run's clock.
  std::chrono::nanoseconds load_time{};
  // How long its devices took to compile their programs, when one did.
  std::optional<contract::metric::PhaseTime> compile_time;
};

// Opens the stage of `run` with `open`, its products' passes taken from
// `feeds`, and digests its layers. `clock` times the load. Gives why the
// render node leaves the run when either fails. The opening cannot be
// interrupted, and neither can the digest, which reads every layer. When
// `leave` is requested during either, the render node leaves as soon as that
// one is over.
std::expected<OpenedStage, EarlyLeave> OpenStage(
    const StageOpener& open, const protocol::RunMessage& run, FrameFeeds& feeds,
    const protocol::Clock& clock, const std::stop_token& leave) {
  const auto start = clock();
  auto stage = open(run, feeds);
  const auto loaded = clock();
  if (!stage.has_value()) {
    return std::unexpected(EarlyLeave{
        .cause = protocol::LeaveCause::kProblem,
        .reason = std::format("cannot open {}: {}", run.scene,
                              stage.error().message()),
    });
  }
  if (leave.stop_requested()) {
    return std::unexpected(AskedToStop());
  }
  auto identity = (*stage)->Identity();
  if (!identity.has_value()) {
    return std::unexpected(EarlyLeave{
        .cause = protocol::LeaveCause::kProblem,
        .reason = std::format("cannot digest the layers of {}: {}", run.scene,
                              identity.error().message()),
    });
  }
  if (leave.stop_requested()) {
    return std::unexpected(AskedToStop());
  }
  return OpenedStage{
      .stage = *std::move(stage),
      .identity = *std::move(identity),
      .load_time =
          std::chrono::duration_cast<std::chrono::nanoseconds>(loaded - start),
      .compile_time = std::nullopt,
  };
}

// Has the devices of `opened`'s stage make their programs ready, and keeps the
// time they took in `opened`. Meanwhile the heartbeats of `sources` name the
// GPUs, which compile, and say how long they have been at it, by `clock`. A CPU
// has nothing to compile. The compile cannot be interrupted, so a stop that
// `leave` asks for meanwhile is answered once it ends.
std::expected<void, EarlyLeave> CompilePrograms(OpenedStage& opened,
                                                BeatSources& sources,
                                                const protocol::Clock& clock,
                                                const std::stop_token& leave)
    UMBRA_EXCLUDES(sources.ready) {
  std::vector<std::string> gpus;
  for (const protocol::NodeDevice& device : sources.node->devices) {
    if (device.kind == contract::metric::DeviceKind::kGpu) {
      gpus.push_back(device.name);
    }
  }
  if (!gpus.empty()) {
    const std::scoped_lock lock(sources.ready);
    sources.compiling =
        CompileSince{.since = clock(), .devices = std::move(gpus)};
  }
  opened.compile_time = opened.stage->CompilePrograms();
  {
    const std::scoped_lock lock(sources.ready);
    sources.compiling.reset();
  }
  if (leave.stop_requested()) {
    return std::unexpected(AskedToStop());
  }
  return {};
}

// Says that the render node of `sources` is ready, with `opened`. kReady goes
// out through `outbox`, after every heartbeat posted before it. From then on,
// the heartbeats of `sources` hold the stage's frames and devices.
void PostReady(Outbox& outbox, OpenedStage& opened, BeatSources& sources)
    UMBRA_EXCLUDES(sources.ready) {
  const std::scoped_lock lock(sources.ready);
  outbox.Post(
      [ready = protocol::NodeReady{
           .devices = sources.node->devices,
           .identity = std::move(opened.identity),
           .load_time = opened.load_time,
           .compile_time = opened.compile_time.transform(
               [](contract::metric::PhaseTime time) {
                 return std::chrono::duration_cast<std::chrono::nanoseconds>(
                     time);
               }),
           .origin = sources.node->origin,
       }](transport::Connection& sending) {
        return protocol::Send(sending, ready);
      });
  sources.stage = opened.stage.get();
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): its inputs and join steps.
RunEnd ServeRun(transport::Link& link, const RenderNode& node,
                const StageOpener& open, const protocol::Clock& clock,
                std::stop_token leave, const protocol::Clock& silence) {
  if (link.control == nullptr) {
    return RunEnd::kCoordinatorNodeLost;
  }
  transport::Connection& connection = *link.control;
  const auto run = AwaitRun(connection, leave);
  if (!run.has_value()) {
    return run.error();
  }
  if (const auto same = CheckKind(*run, node); !same.has_value()) {
    return LeaveBeforeJoining(connection, same.error());
  }
  // Nothing reads the connection while the stage opens. The heartbeats that
  // come meanwhile wait to be read, and are heard before the silence is judged.
  protocol::SilenceWatch watch(silence);
  // Destroyed after the stage, whose products take their passes from it.
  // Its sends are not watched: the silence of the coordinator node is this
  // render node's way out of a connection that no longer moves.
  Outbox outbox(connection, silence,
                {
                    .peer = "the coordinator node",
                    .films = OutboxOptions::Films::kBetweenPosts,
                    .sends = OutboxOptions::Sends::kUnwatched,
                    .at_end = OutboxOptions::AtEnd::kSendsPosted,
                });
  FrameFeeds feeds(outbox, clock);
  std::expected<OpenedStage, EarlyLeave> opened;
  // Beats from the run on, while the stage opens too. The beat stops before
  // the stage, the feeds and the outbox it reads are destroyed.
  BeatSources sources{
      .feeds = &feeds,
      .ready = {},
      .stage = nullptr,
      .compiling = std::nullopt,
      .node = &node,
      .host = &link.host,
  };
  const std::jthread beating(Beat, std::ref(outbox), std::cref(sources),
                             std::cref(clock));
  opened = OpenStage(open, *run, feeds, clock, leave);
  if (!opened.has_value()) {
    return LeaveBeforeJoining(connection, opened.error());
  }
  if (const auto compiled = CompilePrograms(*opened, sources, clock, leave);
      !compiled.has_value()) {
    return LeaveBeforeJoining(connection, compiled.error());
  }
  PostReady(outbox, *opened, sources);
  // A kReady not sent leaves the connection closed, which the wait finds.
  if (const auto ended = AwaitAcceptance(connection, leave, watch)) {
    return *ended;
  }
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined the run of {}",
                 link.render_node, link.host, run->scene);
  return FrameService(connection, outbox, *run, node, *opened->stage, feeds,
                      silence, opened->compile_time, std::move(leave))
      .Run();
}

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
