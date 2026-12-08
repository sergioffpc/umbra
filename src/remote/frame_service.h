// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The service of a run's frames on a render node, once it has joined: the
// calling thread receives the coordinator's messages and hands them on,
// the blocks to the frame's feeds (src/remote/frame_feeds.h) and the
// frames announced to a thread of its own, which syncs, commits and
// finishes each on the stage, the next synced while one renders
// (docs/adr/0036-frames-render-one-after-another.md), and posts its
// figures once it is over; and the heartbeat, which says the render node
// is alive. The run they serve, and its steps, are in
// src/remote/render_node.cc; what the render node exchanges with the
// coordinator is in include/umbra/remote/render_node.h.

#ifndef UMBRA_REMOTE_FRAME_SERVICE_H_
#define UMBRA_REMOTE_FRAME_SERVICE_H_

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
#include <thread>
#include <utility>
#include <vector>

#include "frame_feeds.h"
#include "outbox.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// How long a Receive waits before the render node, joining or serving
// its frames, looks at its run again.
inline constexpr std::chrono::milliseconds kPoll{250};

// How the frames have gone so far: rendering; or the render node left the
// run, having sent its films, cleanly or failing.
enum class FrameState : std::uint8_t { kRendering, kLeft, kFailed };

// Posts a heartbeat of `feeds` through `outbox` every kHeartbeatInterval
// of `clock`, until `stop` is requested; the outbox logs one not sent at
// debug only, since the thread that receives finds the connection closed.
void Beat(const std::stop_token& stop, Outbox& outbox, const FrameFeeds& feeds,
          const Clock& clock);

// The frames of a run on the render node: the calling thread receives the
// coordinator's messages, hands the blocks to the feeds and the frames
// announced to a thread of its own, which goes through them on the stage,
// one synced ahead.
class FrameService {
 public:
  // Renders the frames of `run`, announced on `connection`, on `stage`, its
  // products' passes from `feeds`, judging the coordinator's silence on
  // `clock`; all outlive it.
  // It leaves the run cleanly once `leave` is requested.
  // NOLINTNEXTLINE(readability-function-size): the service's inputs.
  FrameService(cluster::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
               Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const RunMessage& run UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const RenderNode& node UMBRA_LIFETIME_CAPTURE_BY_THIS,
               NodeStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
               FrameFeeds& feeds UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
               std::stop_token leave)
      : connection_(&connection),
        outbox_(&outbox),
        run_(&run),
        node_(&node),
        stage_(&stage),
        feeds_(&feeds),
        silence_(clock),
        leave_(std::move(leave)) {}

  // Receives and acts on the coordinator's messages until the run ends.
  [[nodiscard]] RunEnd Run();

 private:
  // Receives the next message, if one arrives within kPoll, and acts on
  // it; gives how the run ends, when it does: kCoordinatorLost, the
  // connection closed, once the coordinator has been silent for kSilence.
  [[nodiscard]] std::optional<RunEnd> Step();

  // Whether the coordinator, as a receive of `status` heard it, has been
  // silent for kSilence: then it is lost, said so, and the connection
  // closed. A message heard restarts the silence.
  [[nodiscard]] bool IsSilent(cluster::ReceiveStatus status);

  // The render node has left, its leave sent, which ends the run as
  // `left`: the coordinator closes the connection once it has read the
  // leave, which a close of this end's would drop. One that does not
  // within kSilence is not waited for. Gives `left` once the run ends.
  [[nodiscard]] std::optional<RunEnd> AwaitClose(RunEnd left);

  // The run has ended, the last frame's figures posted: the coordinator
  // closes the connection once it has read them, which a close of this
  // end's could drop. One that does not within kSilence is not waited for.
  void AwaitCoordinatorClose();

  // How the run ends once the frames' thread has left it, saying so; none
  // while it renders.
  [[nodiscard]] std::optional<RunEnd> Left() const;

  // Has the render node leave the run cleanly for `reason`: its feeds hand
  // out no more passes, its devices finish their batches, the films of
  // what they rendered go, and the frames' thread then says it leaves
  // (kLeave). Once only.
  void StartLeaving(std::string reason) UMBRA_EXCLUDES(mutex_);

  // Acts on a message of `kind` whose payload is `payload`; gives how the
  // run ends, when it does.
  [[nodiscard]] std::optional<RunEnd> Handle(
      cluster::MessageKind kind, std::span<const std::byte> payload);

  // Hands the frame announced in `payload` to the frame's thread; gives
  // kFailed for a malformed one.
  [[nodiscard]] std::optional<RunEnd> Announced(
      std::span<const std::byte> payload);

  // The next frame announced, waiting for it; none once the run ends, or
  // the render node leaves.
  [[nodiscard]] std::optional<FrameAnnouncement> NextAnnounced()
      UMBRA_EXCLUDES(mutex_);

  // On the frame's thread: syncs the first frame announced, then, for each
  // frame, checks its products, commits it, syncs the next frame of the
  // run while it renders, finishes it and waits for the next announcement.
  // A failure, or a mismatch of products, ends the frames: the calling
  // thread ends the run.
  //
  // Once a frame is finished, its figures go as it ends: with the next
  // announcement, or the run's end, or with the leave of a render node
  // that leaves cleanly. Its devices waited for work from its finish to
  // its end.
  void Frames();

  // Frame `number` is finished: waits for the next announcement, and gives
  // it, then sends the frame's figures; none once the run ends, or the
  // render node leaves, after which the figures went as the run ended, or
  // with the leave.
  [[nodiscard]] std::optional<FrameAnnouncement> AwaitNextReporting(
      std::uint32_t number);

  // Whether frame `announced`, whose sync gave `synced`, can render: it
  // synced, and its products are those announced. Otherwise leaves the
  // run, saying why.
  [[nodiscard]] bool IsRenderable(
      const FrameAnnouncement& announced,
      const std::expected<std::vector<std::string>, core::Error>& synced);

  // Syncs frame `number` on the host, its feeds prepared, and gives its
  // products.
  [[nodiscard]] std::expected<std::vector<std::string>, core::Error> Sync(
      std::uint32_t number);

  // The figures of frame `number`, finished, whose devices then waited
  // `tail` for it to end; the load with the first frame's.
  [[nodiscard]] RenderNodeFigures FiguresOf(
      std::uint32_t number, std::chrono::steady_clock::duration tail);

  // The figures of the `index`th device of the render node over the frame
  // `stage` measured, whose devices waited `tail` from its finish to its
  // end: its commit and fit, as the stage measured them, or as it
  // committed when the stage measured nothing, and its render of each
  // product, its waits summed, the tail with them for a device that fit.
  [[nodiscard]] DeviceFigures DeviceFiguresOf(
      const render::FrameStatistics& stage, std::size_t index,
      render::PhaseTime tail) const;

  // Sends `figures` through the outbox, after what it holds.
  void PostFigures(RenderNodeFigures figures);

  // Renders frame `number`, synced, of `products` products: commits it on
  // the devices, says so, with its products' views, syncs the next frame of the
  // run, if any, into next_ while the devices render it, then finishes it, each
  // product's film sent as it is merged.
  [[nodiscard]] std::expected<void, core::Error> Render(std::uint32_t number,
                                                        std::size_t products);

  // Leaves the run, for `reason`: says why (kLeave), and has the calling
  // thread end it.
  void Leave(const std::string& reason);

  // The render failed, for `reason`, as `message` says: the devices have
  // stopped, each after its batch, and the films of what they rendered
  // have gone, so the render node leaves the run, saying why, which the
  // run survives.
  void LeaveFailed(const std::string& reason, const std::string& message)
      UMBRA_EXCLUDES(mutex_);

  // Whether the render node leaves the run cleanly, which has not ended.
  [[nodiscard]] bool IsLeaving() const UMBRA_EXCLUDES(mutex_);

  // Once the frames are done with, as the render node leaves cleanly:
  // says why (kLeave), its films sent, with `figures`, those of the frame
  // it leaves, if any, and has the calling thread end the run. Nothing when
  // it does not leave.
  void SayLeaving(std::optional<RenderNodeFigures> figures)
      UMBRA_EXCLUDES(mutex_);

  // Sends `leave` through the outbox, after what it holds. The state says
  // the render node has left before the leave is posted: the coordinator
  // closes the connection once it reads it, and the calling thread, which
  // then finds it closed, must take that close for the end of a leave, not
  // for a lost coordinator. The calling thread's kSilence wait for that
  // close thus starts as the leave is posted, not sent: an outbox that
  // takes longer than that to send it is stalled already.
  void PostLeave(NodeLeave leave);

  // The frames failed, as `message` says: logs it and has the calling
  // thread end the run. Once the run has ended, a frame cut short by its
  // end is no failure: its message is only a debug line.
  void Fail(const std::string& message) UMBRA_EXCLUDES(mutex_);

  // Ends the run as `how`: the feeds hand out nothing more, the frame's
  // thread waits for no announcement, and returns once its frame, if any,
  // has finished, and, for a run the coordinator ended, once the
  // coordinator has closed the connection, the last figures read.
  RunEnd End(RunEnd how);

  // How the frames have gone so far, as the frame's thread last said;
  // the calling thread reads it after each receive.
  [[nodiscard]] FrameState State() const UMBRA_EXCLUDES(mutex_);

  // Says, on the frame's thread, how the frames have gone.
  void SetState(FrameState state) UMBRA_EXCLUDES(mutex_);

  // The span of a frame on the render node, from the start of its sync:
  // the state of the system over it, and its start.
  struct FrameSpan {
    core::SystemMeter meter;
    std::chrono::steady_clock::time_point start =
        std::chrono::steady_clock::now();
  };

  cluster::Connection* connection_;
  Outbox* outbox_;
  const RunMessage* run_;
  const RenderNode* node_;
  NodeStage* stage_;
  FrameFeeds* feeds_;
  // On the frame's thread alone: the spans of the frame rendering and of
  // the frame synced ahead, the commit of the frame rendering, each
  // device's, and whether the load has gone with a frame's figures.
  std::optional<FrameSpan> span_;
  std::optional<FrameSpan> next_span_;
  std::vector<DeviceCommit> committed_;
  enum class Load : std::uint8_t { kToSend, kSent };
  Load load_ = Load::kToSend;
  // How long the coordinator has been silent, its heartbeats included:
  // judged only when a receive found nothing waiting (see liveness.h).
  SilenceWatch silence_;
  // Requested when the render node is to leave the run.
  std::stop_token leave_;
  // When the calling thread found that the render node had left, its
  // leave sent: the time it waits for the coordinator to close runs from
  // then, on the steady clock, since a test's own may stand still.
  std::optional<std::chrono::steady_clock::time_point> left_at_;
  // The products of the frame synced ahead, or why its sync failed: the
  // frame's thread's alone.
  std::expected<std::vector<std::string>, core::Error> next_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Signalled when a frame is announced or the run ends; waits on mutex_
  // itself.
  std::condition_variable_any changed_;
  FrameState state_ UMBRA_GUARDED_BY(mutex_) = FrameState::kRendering;
  // The frames announced that the frame's thread has not taken yet.
  std::vector<FrameAnnouncement> announced_ UMBRA_GUARDED_BY(mutex_);
  // Whether the run has ended, after which no frame is announced.
  enum class Ended : std::uint8_t { kNo, kYes };
  Ended ended_ UMBRA_GUARDED_BY(mutex_) = Ended::kNo;
  // Why the render node leaves, once it does.
  std::optional<std::string> leaving_ UMBRA_GUARDED_BY(mutex_);
  // Goes through the frames; destroyed first.
  std::optional<std::jthread> rendering_;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_FRAME_SERVICE_H_
