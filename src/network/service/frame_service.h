// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The service of a run's frames on a render node, from the moment the
// coordinator node accepts the render node to the end of its run.
// src/network/service/render_node.cc has the steps of the whole run.
// include/umbra/network/service/render_node.h says what the render node and the
// coordinator node tell each other.
//
// The problem. A render node has to do several things at once. The sync, the
// commit and the render of a frame take long. Meanwhile the coordinator node
// sends more zones and grants films, and the devices need the zones soon. The
// coordinator node also has to hear that the render node is alive.
//
// The solution. Three threads, each with one job:
//
// - The calling thread receives the coordinator node's messages, and hands them
//   on at once. The zones and the grants of films go to the frame's feeds
//   (src/network/service/frame_feeds.h). The frames announced go to the frame's
//   thread.
// - The frame's thread takes the frames one after another. It syncs, commits
//   and finishes each on the stage, and syncs the next while one renders
//   (docs/adr/0036-frames-render-one-after-another.md). Once a frame is over,
//   it posts the frame's figures.
// - The heartbeat's thread sends a heartbeat every second. It starts earlier
//   than the other two jobs, with the run.
//
// The file also holds what the start of the run, in
// src/network/service/render_node.cc, shares with the service: how the render
// node finds its coordinator node silent, and how it waits for it to close the
// connection.

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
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
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/service/outbox.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// How long one Receive waits for a message. Between two of them, the calling
// thread sees whether the render node is to leave, and whether the coordinator
// node is silent. The heartbeat's thread looks at its clock as often.
inline constexpr std::chrono::milliseconds kPoll{250};

// Why a render node leaves once its own process is asked to stop, as its kBye
// says.
inline constexpr std::string_view kAskedToStop = "it was asked to stop";

// How the frames have gone so far:
// - kRendering: they still render;
// - kLeft: the render node left the run as it was asked to, its films sent;
// - kFailed: the frames failed. The render node has said why (kBye), unless the
//   failure was a frame announced out of order.
enum class FrameState : std::uint8_t { kRendering, kLeft, kFailed };

// A compile of the GPU programs that the heartbeats tell of while it lasts.
struct CompileSince {
  // When it began, by the run's clock.
  std::chrono::steady_clock::time_point since;
  // The devices that compile, by name.
  std::vector<std::string> devices;
};

// What the heartbeats tell of, all of which outlives them: how far `feeds` are,
// and the live figures of the devices of `stage`, which render for `node` on
// `host`.
struct BeatSources {
  // The feeds of the frames, which say how far each product frame is.
  const FrameFeeds* feeds;
  // Guards `stage`. One hold covers building a heartbeat and posting it.
  // Another covers posting kReady and setting `stage`. The outbox sends in the
  // order of the posts. So the heartbeats sent before kReady hold nothing of
  // the stage, and those sent after it do.
  //
  // Under `ready`, a heartbeat reads the feeds, the devices and the machine,
  // and is posted. So `ready` comes before the feeds' lock (frame_feeds.h)
  // and the outbox's (outbox.h). It also comes before the locks of the
  // figures that a heartbeat reads: the wait sampler's
  // (include/umbra/base/machine/wait_sampler.h), the live devices'
  // (src/base/machine/live_devices.cc), and those of the devices' meters
  // (include/umbra/base/machine/node_figures.h,
  // src/device/gpu/backend/nvml.h).
  mutable std::mutex ready;
  // Null until the render node is ready (kReady). A heartbeat then holds
  // nothing of a frame, a pass or a device.
  const NodeStage* UMBRA_NULLABLE stage UMBRA_GUARDED_BY(ready);
  // The compile of the GPU programs, while it lasts: when it began, by the
  // run's clock, and the devices that compile. None at any other time.
  std::optional<CompileSince> compiling UMBRA_GUARDED_BY(ready);
  // The render node, whose devices the board names.
  const RenderNode* node;
  // The host name of the render node's machine, which the board names too.
  const base::identity::HostName* host;
};

// Posts a heartbeat of `sources` through `outbox` every kHeartbeatInterval
// of `clock`, until `stop` is requested. Once the render node is ready,
// each heartbeat puts the devices' figures on the process's board too, under
// the id of no render node, so that `umbra join` shows its own devices
// (include/umbra/base/machine/live_devices.h). They go off the board as the
// beat stops. The outbox logs a heartbeat not sent at
// debug level only, since the thread that receives finds the connection closed.
void Beat(const std::stop_token& stop, Outbox& outbox,
          const BeatSources& sources, const protocol::Clock& clock);

// Whether the coordinator node on `connection` has been silent for kSilence, as
// a receive of `status` heard it. A silent coordinator node is lost: the
// function logs it and closes the connection. A message heard restarts
// `silence`.
[[nodiscard]] bool IsSilent(transport::Connection& connection,
                            transport::ReceiveStatus status,
                            protocol::SilenceWatch& silence);

// Waits for the coordinator node to close `connection`, once the render node
// has sent its last message. The coordinator node closes it once it has read
// that message. If this end closed first, the message could be lost on the way.
// What arrives meanwhile is read and dropped. After kSilence, this end closes.
void AwaitCoordinatorNodeClose(transport::Connection& connection);

// The frames of a run on the render node, as the file's description says: the
// calling thread receives, and the frame's thread goes through the frames on
// the stage, one synced ahead.
class FrameService {
 public:
  // Renders the frames of `run`, announced on `connection`, on `stage`. The
  // products take their passes from `feeds`. The service judges the
  // coordinator node's silence on `clock`. `compile` is the time the stage's
  // devices took to compile their programs, if they compiled any, which goes
  // with the first frame's figures. Every argument outlives the service. It
  // leaves the run cleanly once `leave` is requested.
  // NOLINTNEXTLINE(readability-function-size): the service's inputs.
  FrameService(transport::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
               Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const protocol::RunMessage& run UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const RenderNode& node UMBRA_LIFETIME_CAPTURE_BY_THIS,
               NodeStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
               FrameFeeds& feeds UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
               std::optional<contract::metric::PhaseTime> compile,
               std::stop_token leave)
      : connection_(&connection),
        outbox_(&outbox),
        run_(&run),
        node_(&node),
        stage_(&stage),
        feeds_(&feeds),
        silence_(clock),
        compile_(compile),
        leave_(std::move(leave)) {}

  // Receives and acts on the coordinator node's messages until the run ends.
  [[nodiscard]] RunEnd Run();

 private:
  // Receives the next message, if one arrives within kPoll, and acts on
  // it. Gives how the run ends, when it ends. It gives kCoordinatorNodeLost
  // when the connection closes or fails before the render node has left,
  // or once the coordinator node has been silent for kSilence.
  [[nodiscard]] std::optional<RunEnd> Step();

  // Has the coordinator node close the connection, once the render node has
  // posted its kBye. The coordinator node closes it once it has read the kBye.
  // If this end closed first, the kBye could be lost on the way. Gives none
  // while the wait goes on. After kSilence, this end closes, and the run ends
  // as `left`.
  [[nodiscard]] std::optional<RunEnd> AwaitClose(RunEnd left);

  // How the run ends, once the frame's thread has left it. Gives none
  // while the frames render.
  [[nodiscard]] std::optional<RunEnd> Left() const;

  // Has the render node leave the run for `reason`, as it was asked to. Only
  // the first call counts:
  // 1. The feeds hand out no more passes.
  // 2. The devices finish their batches.
  // 3. The films of what they rendered go.
  // 4. The frame's thread then says that the render node leaves (kBye).
  void StartLeaving(std::string reason) UMBRA_EXCLUDES(mutex_);

  // Acts on a message of `kind` whose payload is `payload`. Gives how the
  // run ends, when it ends.
  [[nodiscard]] std::optional<RunEnd> Handle(
      transport::MessageKind kind, std::span<const std::byte> payload);

  // Hands the frame announced in `payload` to the frame's thread. A
  // malformed frame, or one past the run's frames, closes the connection
  // and gives kFailed.
  [[nodiscard]] std::optional<RunEnd> Announced(
      std::span<const std::byte> payload);

  // Takes the field chunk in `payload`, and hands the field to the frame's
  // guidance once it is whole. A malformed chunk, or one that does not
  // continue its field, closes the connection and gives kFailed.
  [[nodiscard]] std::optional<RunEnd> FieldChunk(
      std::span<const std::byte> payload);

  // The next frame announced, waiting for it. Gives none once the render
  // node leaves, or once the run ends with no frame waiting.
  [[nodiscard]] std::optional<protocol::FrameAnnouncement> NextAnnounced()
      UMBRA_EXCLUDES(mutex_);

  // Goes through the frames, on the frame's thread:
  // 1. Syncs the first frame announced.
  // 2. For each frame, checks its products and commits it.
  // 3. Syncs the frame that is announced next while the frame renders.
  // 4. Finishes the frame, and waits for the next announcement.
  // A failure ends the frames, as does a mismatch of products or a frame
  // announced out of order. The calling thread then ends the run.
  //
  // A finished frame's figures go as the frame ends. It ends with the next
  // announcement, with the run's end, or with a clean leave. The figures
  // go in the leave then. The devices waited for work from the frame's
  // finish to its end.
  void Frames();

  // Waits for the announcement after frame `number`, which is finished.
  // Then sends the frame's figures, and gives the announcement. Gives none
  // once the run ends or the render node leaves. The figures then go as
  // the run ends, or with the leave.
  [[nodiscard]] std::optional<protocol::FrameAnnouncement> AwaitNextReporting(
      base::quantity::FrameIndex number);

  // Whether frame `announced`, whose sync gave `synced`, can render. It
  // can when it synced and its products are those announced. Otherwise
  // the render node leaves the run, saying why.
  [[nodiscard]] bool IsRenderable(
      const protocol::FrameAnnouncement& announced,
      const std::expected<std::vector<std::string>, base::core::Error>& synced);

  // Prepares the feeds of frame `number`, starts its span, and syncs it on
  // the host. Gives its products.
  [[nodiscard]] std::expected<std::vector<std::string>, base::core::Error> Sync(
      base::quantity::FrameIndex number);

  // The figures of frame `number`, which is finished. Its devices then
  // waited `tail` for it to end. The first frame's figures hold the load
  // too.
  [[nodiscard]] protocol::RenderNodeFigures FiguresOf(
      base::quantity::FrameIndex number,
      std::chrono::steady_clock::duration tail);

  // The figures of the render node's `index`th device over the frame
  // `stage` measured. The devices waited `tail` from the frame's finish to
  // its end. The figures hold:
  // - the device's commit and fit, as the stage measured them, or as the
  //   device committed when the stage measured nothing;
  // - for a device that fit, its render of each product;
  // - for a device that fit, its waits summed, `tail` included.
  [[nodiscard]] protocol::DeviceFigures DeviceFiguresOf(
      const contract::metric::FrameStatistics& stage,
      base::quantity::DeviceIndex index,
      contract::metric::PhaseTime tail) const;

  // Sends `figures` through the outbox, after what the outbox holds.
  void PostFigures(protocol::RenderNodeFigures figures);

  // Renders the frame of `announced`, already synced:
  // 1. Begins its feeds and commits it on the devices.
  // 2. Says so (kCommitted), with its products' views.
  // 3. Syncs the frame that `announced` names as the next, if any, into next_,
  //    while the devices render this one.
  // 4. Finishes the frame. Each product's last partial film is sent.
  [[nodiscard]] std::expected<void, base::core::Error> Render(
      const protocol::FrameAnnouncement& announced);

  // Leaves the run for a problem that gives no error, `reason`. Says why
  // (kBye), and has the calling thread end the run.
  void Leave(const std::string& reason);

  // Leaves the run because the render failed, for `reason`, as `message`
  // says. The devices have stopped, each after its batch. The films of what
  // they rendered have gone. The render node says why it leaves, and the
  // run survives. After the run's end, the failure is only a debug line.
  void LeaveFailed(const std::string& reason, const std::string& message)
      UMBRA_EXCLUDES(mutex_);

  // Whether the render node leaves the run cleanly, and the run has not
  // ended.
  [[nodiscard]] bool IsLeaving() const UMBRA_EXCLUDES(mutex_);

  // Says why the render node leaves cleanly (kBye), once the frames are
  // done with and its films sent. The leave carries `figures`, those of the
  // frame it leaves, if any. The calling thread then ends the run. Does
  // nothing when the render node does not leave.
  void SayLeaving(std::optional<protocol::RenderNodeFigures> figures)
      UMBRA_EXCLUDES(mutex_);

  // Sends `bye` through the outbox, after what the outbox holds. The caller
  // first sets the state to say that the render node has left. The coordinator
  // node closes the connection as it reads `bye`, and the calling thread must
  // take that for the end of a leave, not for a lost coordinator node. So the
  // calling thread's wait of kSilence for the close starts about when `bye` is
  // posted, not when it is sent.
  void PostLeave(protocol::NodeBye bye);

  // Records that the frames failed, as `message` says. Logs the message
  // and has the calling thread end the run. Once the run has ended, a frame
  // cut short by the end is no failure. Its message is then only a debug
  // line.
  void Fail(const std::string& message) UMBRA_EXCLUDES(mutex_);

  // Ends the run as `how`:
  // 1. The feeds hand out nothing more.
  // 2. The frame's thread waits for no more announcements.
  // 3. Waits for the frame's thread to finish its frame, if any.
  // 4. For a run the coordinator node ended, waits for the coordinator node to
  //    read the last figures and close the connection, for kSilence at most.
  RunEnd End(RunEnd how);

  // How the frames have gone so far, as the frame's thread last said. The
  // calling thread reads it after each receive.
  [[nodiscard]] FrameState State() const UMBRA_EXCLUDES(mutex_);

  // Says, on the frame's thread, how the frames have gone.
  void SetState(FrameState state) UMBRA_EXCLUDES(mutex_);

  // The span of a frame on the render node, from the start of its sync. It
  // holds the state of the system over the span, and the span's start.
  struct FrameSpan {
    base::machine::SystemMeter meter;
    std::chrono::steady_clock::time_point start =
        std::chrono::steady_clock::now();
  };

  transport::Connection* connection_;
  Outbox* outbox_;
  const protocol::RunMessage* run_;
  const RenderNode* node_;
  NodeStage* stage_;
  FrameFeeds* feeds_;
  // The frame's thread alone uses these members:
  // - the spans of the frame rendering and of the frame synced ahead;
  // - each device's commit of the frame rendering;
  // - whether the load has gone with a frame's figures.
  std::optional<FrameSpan> span_;
  std::optional<FrameSpan> next_span_;
  std::vector<protocol::DeviceCommit> committed_;
  enum class Load : std::uint8_t { kToSend, kSent };
  Load load_ = Load::kToSend;
  // How long the coordinator node has been silent; its heartbeats count as
  // speech. It is judged only when a receive found nothing waiting (see
  // liveness.h).
  protocol::SilenceWatch silence_;
  // The time the devices took to compile their programs, which goes with the
  // load, or none when they compiled none.
  std::optional<contract::metric::PhaseTime> compile_;
  // Requested when the render node is to leave the run.
  std::stop_token leave_;
  // When the calling thread found that the render node had left, its
  // leave posted. The wait for the coordinator node to close runs from then. It
  // runs on the steady clock, since a test's own clock may stand still.
  std::optional<std::chrono::steady_clock::time_point> left_at_;
  // The products of the frame synced ahead, or why its sync failed. The
  // frame's thread alone uses it.
  std::expected<std::vector<std::string>, base::core::Error> next_;
  // The field whose chunks are coming. The calling thread alone uses it.
  protocol::FieldAssembly field_;
  // Guards everything below. The service logs under it, so it comes before
  // the log sink's (include/umbra/base/diagnostic/log.h).
  mutable std::mutex mutex_;
  // Signalled when a frame is announced, the render node starts leaving or
  // the run ends. It waits on mutex_ itself.
  std::condition_variable_any changed_;
  FrameState state_ UMBRA_GUARDED_BY(mutex_) = FrameState::kRendering;
  // The frames announced that the frame's thread has not taken yet.
  std::vector<protocol::FrameAnnouncement> announced_ UMBRA_GUARDED_BY(mutex_);
  // Whether the run has ended. No frame is announced after.
  enum class Ended : std::uint8_t { kNo, kYes };
  Ended ended_ UMBRA_GUARDED_BY(mutex_) = Ended::kNo;
  // Why the render node leaves, once it does.
  std::optional<std::string> leaving_ UMBRA_GUARDED_BY(mutex_);
  // The frame's thread, which goes through the frames. It is destroyed
  // first.
  std::optional<std::jthread> rendering_;
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
