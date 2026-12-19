// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run on the coordinator node, once the run is prepared. The run renders its
// frames one after another. It hands out each frame's passes, writes the
// frame while the next frame renders, and then reports the frame.
// src/coordinator/run/coordinator_node.cc prepares the run.
// src/coordinator/run/run.cc says how the run renders, writes and reports its
// frames.

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "checkpoints.h"
#include "frame_measures.h"
#include "frame_run.h"
#include "frame_write.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/cancel_confirmation.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// What the run reads of its stage, all of it before the run begins. The
// coordinator node opens the stage only to read this. It closes the stage
// before it sends any render node the run. The coordinator node's composed
// scene thus never sits in memory beside a render node's.
struct StageRead {
  // The path of the RenderSettings prim the run renders with.
  std::string settings;
  // The products of each frame of the request, by the frame's index.
  std::vector<std::vector<contract::product::RenderProduct>> products;
  // The stage's timeCodesPerSecond, which each frame's files record.
  base::quantity::TimeCodesPerSecond time_codes_per_second{0.0};
  // The stage identity, which a render node's stage identity must match.
  contract::provenance::StageIdentity identity;
};

// Where a run starts. `frame` is the index of the first frame to render.
// `resumed` is the frame in progress of the checkpoint the run resumes from,
// which is that first frame. A new run has no `resumed`.
struct RunStartAt {
  base::quantity::FrameIndex frame;
  std::optional<checkpoint::CheckpointFrame> resumed;
};

// A frame that has rendered and is not reported yet. It holds the frame's
// report so far, the meter of the coordinator node's system since the frame's
// announcement, and when the announcement was.
struct PendingReport {
  FrameReport report;
  base::machine::SystemMeter meter;
  std::chrono::steady_clock::time_point announced;
};

// Whether a frame is reported even though figures of it may be missing.
enum class Force : std::uint8_t { kNo, kYes };

// A run of `request`, with its checkpoints. The run renders the frames one
// after another. Each frame goes through four steps:
//
// 1. The run announces the frame once the frame before is folded.
// 2. The run hands out the frame's passes and folds its films.
// 3. The run denoises and writes the frame while the next frame renders.
// 4. The run reports the frame once its write has ended and its figures
//    are in.
class Run {
 public:
  // The run of `request`, with what `read` holds of its stage. The render
  // nodes of `members` render it, and `clock` times its films' rates. All
  // four outlive the run. `product_films` holds the product films, reserved for
  // the run. The run starts at `from`. It writes its checkpoints with
  // `checkpoints`, when there are any.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const StageRead& read UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<contract::film::ProductFilm> product_films,
      const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      RunStartAt from, std::unique_ptr<Checkpoints> checkpoints)
      : request_(&request),
        read_(&read),
        members_(&members),
        product_films_(std::move(product_films)),
        pace_{
            .rates = {},
            .clock = &clock,
        },
        from_(std::move(from)),
        checkpoints_(std::move(checkpoints)),
        settle_([this] { return Settled(); }) {}

  // Renders every frame, and then ends the run. It waits for the last
  // frame's figures, reports that frame, and closes the connections. When
  // asked, it stops the run instead: suspended, with its checkpoint written,
  // or cancelled. It deletes the checkpoint of a run that completes or is
  // cancelled.
  [[nodiscard]] std::expected<RunFigures, base::core::Error> Render();

 private:
  // Ends the run's checkpoints, when there are any, once the run ended as
  // `rendered` says. It deletes the checkpoint of a run that completed or
  // was cancelled. It keeps the checkpoints' figures in `figures`. Fails as
  // the removal does.
  [[nodiscard]] std::expected<void, base::core::Error> EndCheckpoints(
      const std::expected<checkpoint::RunStop, base::core::Error>& rendered,
      RunFigures& figures);

  // Renders and writes every frame from the first frame to render. It adds
  // the figures of each frame's products to `figures`. It reports every
  // frame but the last. The last write has ended when it returns. Gives how
  // the run stopped: kNone when every frame is written.
  [[nodiscard]] std::expected<checkpoint::RunStop, base::core::Error> RenderAll(
      RunFigures& figures);

  // The films of the products of frame `frame`. When the frame is the
  // checkpoint's frame in progress, they resume from the checkpoint's films.
  // Fails as FilmsOf and ResumeFrame do.
  [[nodiscard]] std::expected<std::vector<std::unique_ptr<ProductFrameState>>,
                              base::core::Error>
  ProductFramesOfFrame(base::quantity::FrameIndex frame);

  // Resumes the product frames of `product_frames`, which are frame `frame`'s,
  // from the checkpoint's. It does so only when the run resumes and the frame
  // is the checkpoint's frame in progress. Fails as Resume does.
  [[nodiscard]] std::expected<void, base::core::Error> ResumeFrame(
      base::quantity::FrameIndex frame,
      std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // Writes the checkpoint of frame `frame`, of `product_frames`, when the run
  // has checkpoints. The run is suspended at that frame: every render node is
  // gone, and the frame before is written. Gives kSuspend. Fails as the
  // write does.
  [[nodiscard]] std::expected<checkpoint::RunStop, base::core::Error> Suspend(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // Writes the checkpoint of frame `frame`, of `product_frames`, when the run
  // has checkpoints, so that the run can resume. The run has no render node
  // left at that frame, for `why`, and no cluster to wait for another. The
  // frame before is written. Gives the run's error: `why`, with where the
  // checkpoint is, or why it could not be written.
  [[nodiscard]] base::core::Error Abandon(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
      const base::core::Error& why);

  // How a frame's hand-out ended, as FrameRun gives it. `why` says why the
  // run has no render node left, when the run is abandoned. `pending` is the
  // frame's report so far, which the run finishes once the frame is written.
  struct FrameRan {
    FrameEnd end = FrameEnd::kRendered;
    std::optional<base::core::Error> why;
    PendingReport pending;
  };

  // Stops the run at frame `frame`, of `product_frames`, as `ran` says:
  // suspended, cancelled, or abandoned. The frame before is written. Gives how
  // the run stopped, or the run's error.
  [[nodiscard]] std::expected<checkpoint::RunStop, base::core::Error> Stopped(
      const FrameRan& ran, base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // Handles a frame rendered last that could not be written, for `why`.
  // It writes the checkpoint of that frame, when the run has checkpoints.
  // The run then resumes at that frame, and no later frame's checkpoint
  // leaves it behind. The run gives up what the frame after it rendered
  // meanwhile. Gives the run's error: `why`, with where the checkpoint is,
  // or why it could not be written.
  [[nodiscard]] base::core::Error Unwritten(const base::core::Error& why);

  // Waits for the write under way, when there is one, as Joined does. Then
  // it reports the write's frame, whether its figures are in or not. Fails
  // as Joined or the report does.
  [[nodiscard]] std::expected<void, base::core::Error> JoinedAndReported(
      RunFigures& figures);

  // Waits for the render nodes' figures of the last frame, and then reports
  // that frame. The render nodes send them as the run ends. The wait lasts
  // at most kSilence of the clock that judges a render node silent.
  [[nodiscard]] std::expected<void, base::core::Error> AwaitLastFigures();

  // Keeps the figures that `received` carries from `member`, when it carries
  // any. They come in kFigures, or in a clean kLeave, after which `member`
  // is gone.
  void KeepFigures(Member& member,
                   const network::transport::Received& received);

  // What the run does between two rounds of a frame's loop. A frame whose
  // write failed is not written, so it is not reported. Settled then fails
  // with the write's error. That error ends the frame that renders
  // meanwhile, and the run. Joined gives the run's error. Otherwise Settled
  // reports the frame that rendered last, once it is over, as SettleReport
  // does.
  [[nodiscard]] std::expected<void, base::core::Error> Settled();

  // Reports the frame that rendered last, when it is not reported yet. It
  // waits until the frame's write has ended, and every render node of the
  // frame still in the run has sent its figures. With kYes, it reports once
  // the write is joined, even when some figures are missing. The frame's
  // write did not fail (Settled, Joined): a frame that could not be written
  // is never reported. Never fails, since the request's frame_ended cannot.
  [[nodiscard]] std::expected<void, base::core::Error> SettleReport(
      Force force);

  // Whether every render node of `report` still in the run has sent its
  // figures of the frame. A render node that is lost or gone sends none. A
  // render node that left cleanly sends them with its leave.
  [[nodiscard]] bool HasAllFigures(const FrameReport& report) const;

  // Logs at info what the run's end says: the cluster map, then the
  // findings of the hints.
  void LogRunEnd() const;

  // Logs at info the cluster map of the frames reported, in one message,
  // after the last frame's summary line. Logs nothing when no frame was
  // reported.
  void LogClusterMap() const;

  // Logs at info each finding that the frames' hints fired. It logs a
  // finding once, as the first frame to fire it measured it.
  void LogFindings() const;

  // Whether `hint` is the same finding as one of `logged`.
  [[nodiscard]] static bool IsLogged(
      const std::vector<contract::metric::Hint>& logged,
      const contract::metric::Hint& hint);

  // The report of frame `frame`, of `product_frames`, as the frame is
  // announced. It holds the frame's number and time code, the run's count of
  // frames, and the file systems that the frame's products are written to.
  [[nodiscard]] PendingReport PendingOf(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
      const;

  // Announces frame `frame`, of `product_frames`, hands out its passes and
  // folds its films. It goes on until every product holds every pass, or until
  // the run stops. The frame's product films start once `previous`, the write
  // of the frame before, frees them. Gives how the frame ended, with its
  // report so far.
  [[nodiscard]] std::expected<FrameRan, base::core::Error> RunFrame(
      base::quantity::FrameIndex frame,
      std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
      const FilmRelease& previous);

  // Starts the write of `product_frames`, the product films of frame `frame`,
  // folded whole.
  [[nodiscard]] std::unique_ptr<FrameWrite> WriteOf(
      base::quantity::FrameIndex frame,
      std::vector<std::unique_ptr<ProductFrameState>> product_frames);

  // Waits for the write under way, when there is one, to end. It adds the
  // figures of the write's products to `figures`. The write stays, done,
  // for the frame's report. Fails when the frame could not be written, as
  // Unwritten says.
  [[nodiscard]] std::expected<void, base::core::Error> Joined(
      RunFigures& figures);

  // Gives each of `product_frames`, a frame's products, its "Rendering <file>"
  // line, shown in its turn. It also gives each the progress that counts into
  // the line. The progress starts from the passes of the checkpoint the
  // product resumes from, when there is one.
  static void BeginProgress(
      std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // The announcement of frame `frame`. It names the products of
  // `product_frames` by their prims' paths.
  [[nodiscard]] network::protocol::FrameAnnouncement AnnouncementOf(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
      const;

  // Announces `announced` to every render node in the run. Which devices of
  // a render node fit the frame is unknown until the render node commits
  // it. A render node that the announcement does not reach is lost, as the
  // frame's run finds.
  void Announce(const network::protocol::FrameAnnouncement& announced) const;

  const RunRequest* request_;
  // What the run read of its stage. The stage is closed.
  const StageRead* read_;
  Members* members_;
  // The product film of each product, by product index, reserved for the
  // run.
  std::vector<contract::film::ProductFilm> product_films_;
  // What sizes the blocks, from frame to frame.
  Pace pace_;
  // Where the run starts, and what it resumes from.
  RunStartAt from_;
  // The run's checkpoints, or null for none.
  std::unique_ptr<Checkpoints> checkpoints_;
  // Serves every frame's write, one at a time.
  RunDenoiser denoiser_;
  // The write of the frame rendered last, that frame's number, and the
  // write once it is joined.
  std::unique_ptr<FrameWrite> writing_;
  base::quantity::FrameIndex written_;
  const FrameWrite* UMBRA_NULLABLE joined_ = nullptr;
  // The figures the render nodes sent, kept until their frames' reports
  // take them. Then the frame rendered last, kept until it is reported.
  // Then the reports so far.
  FrameBook book_;
  std::optional<PendingReport> pending_;
  std::vector<FrameReport> reports_;
  // When the run started, which the frames' ends count from.
  std::chrono::steady_clock::time_point start_ =
      std::chrono::steady_clock::now();
  // What a frame's loop does between two rounds: Settled.
  Settle settle_;
  // Whether a cancel is pending, from frame to frame. Its prompt goes away
  // as the run ends.
  CancelConfirmation confirmation_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
