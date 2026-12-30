// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator node's side of a frame's learning phase
// (include/umbra/contract/pass/learning.h says what the phase is).
//
// The problem. A guided frame renders with a guiding field that the frame's
// own paths teach. The coordinator node's own render node traces those paths
// and sends their light samples; the coordinator node trains the field and
// sends it to every render node. Meanwhile the frame's other work goes on:
// render nodes join, beat and leave, and the run may be asked to stop. And no
// render node may take a pass before it has the field, so that every pass of
// the frame renders with the same field.
//
// The solution. FrameLearning keeps where the phase is, and FrameRun's rounds
// move it on (src/coordinator/run/frame_run.h). Training takes a moment, so it
// runs on a thread of its own, and a round looks whether it is done:
//
//   awaiting  the own render node commits the frame ─▶ kLearn, round 0
//   tracing   its round's last kSamples comes        ─▶ trains on a thread
//   training  round r trained ─▶ kField for round r + 1, kLearn round r + 1:
//             tracing
//             the last round trained ─▶ kField for the render, to every
//             render node
//   done      the zone requests are answered; a render node that joins
//             later is sent the field after the frame
//
// In a run with a display, the own render node sends each camera's small
// image after each round. The phase puts its chunks back together, and the
// frame's passes show it (FramePasses::ShowSmallImage).
//
// A run without an own render node has no one to trace. When a frame of such
// a run is guided, the run fails before it begins (CheckGuidedFramesLearn).
// When none is, the run renders, and has no learning phase.
//
// The phase fails, and the run with it, when the own render node is lost or
// leaves before the field is trained, when none of its devices has room for
// the frame, or when Open PGL refuses or fails a training, in any round. It
// also fails when the own render node hangs in a round: no chunk of the
// round's light samples, nor of its small images, comes for kHang (see
// src/coordinator/run/hang_watch.h). A run
// that suspends or cancels stops the phase, which is no failure. A phase
// whose first round's samples carry no light renders the frame unguided:
// there is nothing to guide toward. A later round whose samples carry no
// light teaches nothing, and leaves the field of the rounds before.
//
// The samples of a round have a limit: as many as its passes make
// (FrameLearning::MostSamplesOfRound). A message that brings more is a fault,
// which loses its render node. That is the own render node, so the phase
// fails.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "frame_passes.h"
#include "hang_watch.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The products whose cameras a learning phase traces: of the products of one
// camera prim, the one with the largest data window, the first on a tie. In
// the products' order.
[[nodiscard]] std::vector<base::quantity::ProductIndex> CamerasOf(
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

// Checks that the run of `request` can learn the field of its guided frames.
// `guiding` is the umbra:pathGuiding of each frame, by the frame's index, as
// the RenderSettings prim at `settings` authors it.
//
// Only the coordinator node's own render node traces a learning phase (see
// the file's description), the one that `umbra render` forks. A run with
// --devices=none,cpu or --devices=none,gpu has none (OwnRenderNode::kNone),
// so it cannot guide a frame. Rendered unguided, such a frame would have
// other noise than the frames of its shot that a run with its own render
// node renders. So the check fails with kInvalidArgument when some frame is
// guided and the run has no render node of its own. The error names the prim,
// and the two ways out: give the coordinator node devices, or turn path
// guiding off.
[[nodiscard]] std::expected<void, base::core::Error> CheckGuidedFramesLearn(
    const RunRequest& request, std::string_view settings,
    std::span<const contract::product::PathGuiding> guiding);

// How a frame whose umbra:pathGuiding is `guiding` starts: kGuided when it
// asks for guiding, and kOffInScene when it does not. kGuided says that the
// frame learns; whether it is guided in the end depends on its learning
// phase.
[[nodiscard]] GuidingOutcome GuidingOf(contract::product::PathGuiding guiding);

// Warns once, with one line, that the guiding var is black in the frames that
// render unguided. Each frame has the products of `products` and the
// umbra:pathGuiding of `guiding`, both by the frame's index. The guiding var
// shows a guiding field, and an unguided frame has none
// (include/umbra/contract/product/render_vars.h). Says nothing when no
// unguided frame has a guiding var.
void WarnOfBlackGuidingVar(
    std::span<const std::vector<contract::product::RenderProduct>> products,
    std::span<const contract::product::PathGuiding> guiding);

// The cameras that a learning phase traces, and whether a display shows
// their small images.
struct LearningCameras {
  // Of the products of each camera prim, the one traced (CamerasOf).
  std::vector<base::quantity::ProductIndex> products;
  // The data window of the small image of each of `products`, in their
  // order (contract::pass::LearningImage).
  std::vector<contract::product::PixelWindow> windows;
  // Whether the own render node sends the small images: in a run with a
  // display.
  contract::pass::ImageUse images = contract::pass::ImageUse::kNone;
};

// Whether the field went out in a round, so that the zone requests held
// may be answered.
enum class Released : std::uint8_t { kNo, kYes };

// The learning phase of one frame on the coordinator node (see the file's
// description). The coordinator node's thread calls it.
class FrameLearning {
 public:
  // The phase of `frame`, at `time_code`, which `guiding` (GuidingOf) says
  // learns or not, through `cameras`. `awaited` says whether the own render
  // node may still join; it outlives the phase.
  FrameLearning(base::quantity::FrameIndex frame,
                std::optional<base::quantity::TimeCode> time_code,
                GuidingOutcome guiding, LearningCameras cameras,
                const RenderNodeAwaited& awaited
                    UMBRA_LIFETIME_CAPTURE_BY_THIS);
  FrameLearning(const FrameLearning&) = delete;
  FrameLearning& operator=(const FrameLearning&) = delete;
  FrameLearning(FrameLearning&&) = delete;
  FrameLearning& operator=(FrameLearning&&) = delete;
  // Waits for a training under way.
  ~FrameLearning();

  // Whether the zone requests are held: the frame is guided, and its field
  // has not gone out yet.
  [[nodiscard]] bool IsHolding() const;

  // Takes the commit of the frame by `member`. The own render node's commit
  // starts round 0 of the phase. It fails the phase when none of its devices
  // has room for the frame.
  void Committed(Member& member, Members& members);

  // Takes the kSamples of `member` in `payload`. Samples of another frame,
  // round or render node are dropped. The round's last chunk starts the
  // training. Fails when the payload does not decode, and when its samples,
  // with those that the round has sent, are more than a round's passes make
  // (MostSamplesOfRound). So the samples kept of a round have a limit,
  // whatever the render node sends.
  [[nodiscard]] std::expected<void, Fault> Samples(
      const Member& member, std::span<const std::byte> payload);

  // Takes the kSmallImage of `member` in `payload`. Returns a camera's small
  // image once its last chunk has come, and none before. Drops a chunk of
  // another frame or render node, and every chunk of a phase that shows no
  // small image. Fails when the payload does not decode, or does not continue
  // the image of the chunks before it.
  [[nodiscard]] std::expected<
      std::optional<network::protocol::SmallImageMessage>, Fault>
  SmallImage(const Member& member, std::span<const std::byte> payload);

  // Moves the phase on, at `now` of the coordinator node's clock. The frame
  // calls it as each of its rounds starts, so the phase takes `now` as the
  // time of what the round brings. It looks whether the own render node
  // hangs in the round traced, and whether the training is done, and sends
  // what follows it. Fails when the phase has failed (see the file's
  // description).
  [[nodiscard]] std::expected<Released, base::core::Error> Advance(
      Members& members, std::chrono::steady_clock::time_point now);

  // Sends the field of the render to `member`, which has just been told of
  // the frame, once the field is trained.
  void Announce(Member& member, Members& members) const;

  // Takes the loss or the leave of `member`, for `why`. The own render node's
  // fails the phase while it learns.
  void Gone(const Member& member, std::string_view why);

  // Stops the phase, as the run suspends or cancels, which `why` says. It is
  // no failure.
  void Stop(base::diagnostic::PhaseStop why);

  // What the frame report says of the phase.
  [[nodiscard]] GuidingReport report() const;

  // When the field went out, or the phase stopped. The frame's render phase
  // starts there. None while it learns, and for a frame with no phase.
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> ended()
      const {
    return ended_;
  }

 private:
  // Where the phase is (see the file's description).
  enum class Stage : std::uint8_t {
    kOff,
    kAwaiting,
    kTracing,
    kTraining,
    kDone,
  };

  // What a training gave: the field's bytes, and its time.
  struct Training {
    std::expected<std::vector<std::byte>, base::core::Error> field;
    contract::metric::PhaseTime time{};
  };

  // Fails the phase while it learns, with `error`.
  void Fail(const base::core::Error& error);
  // Fails the phase when the own render node is gone before it committed.
  void CheckOwnComing(const Members& members);
  // Fails the phase when the own render node hangs in the round traced: the
  // wait for the round's parts has lasted kHang.
  void CheckTracing(const Members& members);
  // Asks the own render node to trace round `round`.
  void Learn(contract::pass::RoundIndex round, Members& members);
  // Trains on the round's samples, on the training thread.
  void StartTraining();
  // Acts on what the training gave. Returns whether the field went out.
  [[nodiscard]] Released Trained(Training training, Members& members);
  // Sends `field` to the own render node, for the next round.
  void SendForRound(Members& members, std::vector<std::byte> field) const;
  // Sends the field of the render to every render node in the run, and ends
  // the phase.
  void Release(Members& members, std::vector<std::byte> field);
  // The passes of a small image that a round traces, over every camera.
  [[nodiscard]] base::quantity::PassCount PassesOfRound() const;
  // The most light samples that the passes of a round make, over every
  // camera.
  //
  // A round traces kLearningPasses passes of each camera's small image. A
  // pass traces one path through each pixel of the small image's data
  // window. A path keeps one light sample of each of its first
  // kMostSampledBounces bounces, and none of the later ones
  // (include/umbra/contract/pass/learning.h). A device makes room for as
  // many, and keeps no more. So a round makes at most
  //
  //   kLearningPasses × kMostSampledBounces × the pixels of every small image
  //
  // The small image has one pixel in kLearningStride of the image, across
  // and down (contract::pass::LearningImage). With a stride of 4, an image of
  // 1920 × 1080 pixels has a small image of 1920 / 4 = 480 by 1080 / 4 = 270
  // pixels, which is 129600 pixels. A round of 4 passes, of paths of at most
  // 8 samples each, makes at most 4 × 8 × 129600 = 4147200 samples.
  [[nodiscard]] contract::pass::LightSampleCount MostSamplesOfRound() const;
  // Ends the phase now, as `outcome`.
  void End(GuidingOutcome outcome);

  base::quantity::FrameIndex frame_;
  // What the progress calls the phase: "Learning light for frame 1001".
  std::string name_;
  std::vector<base::quantity::ProductIndex> cameras_;
  contract::pass::ImageUse images_;
  // The data window of the small image of each camera.
  std::vector<contract::product::PixelWindow> windows_;
  const RenderNodeAwaited* awaited_;
  Stage stage_ = Stage::kOff;
  // The round traced or trained.
  contract::pass::RoundIndex round_;
  // The own render node, once it has committed the frame.
  base::identity::RenderNodeId own_ = base::identity::kNoRenderNode;
  // Why the phase failed, once it has.
  std::optional<base::core::Error> failed_;
  // The small image that is arriving from the own render node.
  network::protocol::SmallImageAssembly small_image_;
  // The samples of the round traced, as the bridge takes them.
  std::vector<base::bridge::openpgl::Sample> samples_;
  // What the frame report says of the phase, as far as it has gone. Its
  // `learning` is set as the report is taken.
  GuidingReport report_;
  // When the round traced started.
  std::chrono::steady_clock::time_point tracing_;
  // The coordinator node's clock as of the last Advance, which is the start
  // of the frame's round under way.
  std::chrono::steady_clock::time_point now_;
  // Times the wait for the parts of the round traced: the chunks of its
  // light samples and of its small images.
  HangWatch tracing_parts_;
  // The field, made from round 0's samples, refined by each round's after it.
  // The
  // training thread alone uses it while it runs.
  std::optional<base::bridge::openpgl::Field> field_;
  // The field of the render, once it has gone out, for the render nodes that
  // join later. Empty for a frame that renders unguided.
  std::vector<std::byte> rendering_;
  // The phase's progress, in rounds trained, from the own render node's
  // commit on.
  std::unique_ptr<base::diagnostic::ProgressPhase> progress_;
  // When the phase started, and when it ended.
  std::optional<std::chrono::steady_clock::time_point> started_;
  std::optional<std::chrono::steady_clock::time_point> ended_;
  // Guards `result_`, which the training thread sets: the field's bytes,
  // and the time the training took.
  mutable std::mutex mutex_;
  std::optional<Training> result_ UMBRA_GUARDED_BY(mutex_);
  // The training thread of the round trained, joined as its result is taken.
  std::jthread training_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
