// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run on the coordinator once it is prepared: its frames one after
// another, each handed out, written while the next renders, then reported.
// How it is prepared: see src/coordinator/coordinator.cc; how it renders,
// writes and reports its frames: see src/coordinator/run.cc.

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
#include "umbra/cluster/message.h"
#include "umbra/coordinator/cancel_confirmation.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/coordinator/product_film.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/hints.h"
#include "umbra/render/render_product.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// What the run reads of its stage, all of it before the run begins: the
// coordinator opens the stage only for this, and closes it before any
// render node is sent the run, so that its composed scene never sits in
// memory beside a render node's.
struct StageRead {
  // The path of the RenderSettings prim the run renders with.
  std::string settings;
  // The products of each frame of the request, by the frame's index.
  std::vector<std::vector<render::RenderProduct>> products;
  // The stage's timeCodesPerSecond, which each frame's files record.
  double time_codes_per_second = 0.0;
  // The stage's identity, which a render node's must match.
  render::StageIdentity identity;
};

// Where a run starts: the index of its first frame to render, and the
// frame in progress of the checkpoint it resumes from, that frame's; none
// for a new run.
struct RunStartAt {
  std::uint32_t frame = 0;
  std::optional<render::CheckpointFrame> resumed;
};

// A frame that has rendered and is not reported yet: its report so far,
// the coordinator's system from its announcement, and when that was.
struct PendingReport {
  FrameReport report;
  core::SystemMeter meter;
  std::chrono::steady_clock::time_point announced;
};

// Whether a frame is reported even though figures of it may be missing.
enum class Force : std::uint8_t { kNo, kYes };

// A run of `request`: the frames one after another, each announced once
// the one before is folded, handed out and folded, then denoised and
// written while the next renders, and reported once its write has ended
// and its figures are in; and its checkpoints.
class Run {
 public:
  // The run of `request`, of what `read` holds of its stage, rendered by the
  // render nodes of `members`, its films' rates timed by `clock`; all outlive
  // it. The films of the products are `folds`, reserved for the run. It starts
  // at `from`, and writes its checkpoints with `checkpoints`, if any.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const StageRead& read UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<ProductFilm> folds,
      const remote::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      RunStartAt from, std::unique_ptr<Checkpoints> checkpoints)
      : request_(&request),
        read_(&read),
        members_(&members),
        folds_(std::move(folds)),
        pace_{
            .rates = {},
            .clock = &clock,
        },
        from_(std::move(from)),
        checkpoints_(std::move(checkpoints)),
        settle_([this] { return Settled(); }) {}

  // Renders every frame, then ends the run, waits for the last frame's
  // figures, reports it, and closes the connections; or stops it as it is
  // asked: suspended, its checkpoint written, or cancelled. Deletes the
  // checkpoint of a run that completes or is cancelled.
  [[nodiscard]] std::expected<RunFigures, core::Error> Render();

 private:
  // Ends the run's checkpoints, if any, once it ended as `rendered` says:
  // deletes the checkpoint of a run that completed or was cancelled, and
  // keeps their figures in `figures`. Fails as the removal does.
  [[nodiscard]] std::expected<void, core::Error> EndCheckpoints(
      const std::expected<render::RunStop, core::Error>& rendered,
      RunFigures& figures);

  // Renders and writes every frame from the first to render, each frame's
  // products' figures into `figures`, each frame reported but the last;
  // the last write has ended when it returns. Gives how the run stopped:
  // kNone when every frame is written.
  [[nodiscard]] std::expected<render::RunStop, core::Error> RenderAll(
      RunFigures& figures);

  // The films of the products of frame `frame`, resumed from the
  // checkpoint's when the frame is its frame in progress; fails as
  // FilmsOf and ResumeFrame do.
  [[nodiscard]] std::expected<std::vector<std::unique_ptr<ProductFrameState>>,
                              core::Error>
  FilmsOfFrame(std::uint32_t frame);

  // Has the product frames of `films`, frame `frame`'s, resume from the
  // checkpoint's, when the run resumes and the frame is its frame in
  // progress. Fails as Resume does.
  [[nodiscard]] std::expected<void, core::Error> ResumeFrame(
      std::uint32_t frame,
      std::vector<std::unique_ptr<ProductFrameState>>& films);

  // The run is suspended at frame `frame`, of `films`, every render node
  // gone, the frame before written: writes the checkpoint of the frame,
  // when the run has checkpoints. Gives kSuspend; fails as the write does.
  [[nodiscard]] std::expected<render::RunStop, core::Error> Suspend(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& films);

  // The run has no render node left at frame `frame`, of `films`, for
  // `why`, without a cluster to wait for another, the frame before
  // written: writes the checkpoint of the frame, when the run has
  // checkpoints, so that it resumes. Gives the run's error: `why`, saying
  // where the checkpoint is, or why it could not be written.
  [[nodiscard]] core::Error Abandon(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& films,
      const core::Error& why);

  // How a frame's hand-out ended: as FrameRun gives it, with why the run
  // has no render node left, when it is abandoned, and the frame's report
  // so far, to be finished once it is written.
  struct FrameRan {
    FrameEnd end = FrameEnd::kRendered;
    std::optional<core::Error> why;
    PendingReport pending;
  };

  // The run stops at frame `frame`, of `films`, as `ran` says, the frame
  // before written: suspended, cancelled, or abandoned. Gives how, or the
  // run's error.
  [[nodiscard]] std::expected<render::RunStop, core::Error> Stopped(
      const FrameRan& ran, std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& films);

  // The frame rendered last could not be written, for `why`: writes the
  // checkpoint of that frame, when the run has checkpoints, so that the
  // run resumes at it and no later frame's checkpoint leaves it behind.
  // What the frame after it rendered meanwhile is given up. Gives the run's
  // error: `why`, saying where the checkpoint is, or why it could not be
  // written.
  [[nodiscard]] core::Error Unwritten(const core::Error& why);

  // Waits for the write under way, if any, as Joined does, and reports
  // its frame, its figures in or not; fails as either does.
  [[nodiscard]] std::expected<void, core::Error> JoinedAndReported(
      RunFigures& figures);

  // Waits for the render nodes' figures of the last frame, which they send
  // as the run ends, at most kSilence of the clock that judges a render
  // node silent, then reports it.
  [[nodiscard]] std::expected<void, core::Error> AwaitLastFigures();

  // Keeps the figures `received` carries from `member`, if any: kFigures,
  // or a clean kLeave, after which it is gone.
  void KeepFigures(Member& member, const cluster::Received& received);

  // What the run does between two rounds of a frame's loop. A frame whose
  // write has failed is not written, so it is not reported: fails then,
  // with the write's error, which ends the frame that renders meanwhile,
  // and the run, whose error Joined gives. Reports the frame that rendered
  // last otherwise, once it is over, as SettleReport does.
  [[nodiscard]] std::expected<void, core::Error> Settled();

  // Reports the frame that rendered last, if it is not yet, once its write
  // has ended and every render node of it still in the run has sent its
  // figures; with kYes, its write joined, even though some are missing.
  // Its write did not fail (Settled, Joined): a frame that could not be
  // written is never reported. Fails as the request's frame_ended may not:
  // never.
  [[nodiscard]] std::expected<void, core::Error> SettleReport(Force force);

  // Whether every render node of `report` still in the run has sent its
  // figures of the frame: one lost or gone sends none, unless it left
  // cleanly, which sends them with its leave.
  [[nodiscard]] bool HasAllFigures(const FrameReport& report) const;

  // Logs what the run's end says at info: the cluster map, then the
  // findings of its hints.
  void LogRunEnd() const;

  // Logs the cluster map of the frames reported at info, in one message,
  // after the last frame's summary line; nothing when none was.
  void LogClusterMap() const;

  // Logs at info each finding the frames' hints fired, once, as the first
  // frame to fire it measured it.
  void LogFindings() const;

  // Whether `hint` is the same finding as one of `logged`.
  [[nodiscard]] static bool IsLogged(const std::vector<render::Hint>& logged,
                                     const render::Hint& hint);

  // The report of frame `frame`, of `films`, as it is announced: its
  // number, its time code, the run's count of frames and the file systems
  // its products are written to.
  [[nodiscard]] PendingReport PendingOf(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& films) const;

  // Announces frame `frame`, of `films`, and hands it out and folds it
  // until every product holds every pass, its product films started as
  // `previous`, the frame before's write, frees them, or until the run
  // stops; gives how it ended, with its report so far.
  [[nodiscard]] std::expected<FrameRan, core::Error> RunFrame(
      std::uint32_t frame,
      std::vector<std::unique_ptr<ProductFrameState>>& films,
      const FilmRelease& previous);

  // The write of `films`, frame `frame`'s, folded whole, started.
  [[nodiscard]] std::unique_ptr<FrameWrite> WriteOf(
      std::uint32_t frame,
      std::vector<std::unique_ptr<ProductFrameState>> films);

  // Waits for the write under way, if any, to end, and adds its products'
  // figures to `figures`; it stays, done, for the frame's report. Fails
  // when the frame could not be written, as Unwritten says.
  [[nodiscard]] std::expected<void, core::Error> Joined(RunFigures& figures);

  // Gives each of `films`, a frame's products, its "Rendering <file>"
  // line, shown in its turn, and the progress that counts into it, which
  // starts from the passes of the checkpoint it resumes from, if any.
  static void BeginProgress(
      std::vector<std::unique_ptr<ProductFrameState>>& films);

  // The announcement of frame `frame`, whose products are those of
  // `films`, by their prims' paths.
  [[nodiscard]] remote::FrameAnnouncement AnnouncementOf(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& films) const;

  // Announces `announced` to every render node in the run, whose devices
  // that fit it are not known until it commits it. One the announcement
  // does not reach is lost, as the frame's run finds.
  void Announce(const remote::FrameAnnouncement& announced) const;

  const RunRequest* request_;
  // What the run read of its stage, which is closed.
  const StageRead* read_;
  Members* members_;
  // The product film of each product, by its index, reserved for the run.
  std::vector<ProductFilm> folds_;
  // What sizes the blocks, from frame to frame.
  Pace pace_;
  // Where the run starts, and what it resumes from.
  RunStartAt from_;
  // The run's checkpoints; null for none.
  std::unique_ptr<Checkpoints> checkpoints_;
  // Serves every frame's write, one at a time.
  RunDenoiser denoiser_;
  // The write of the frame rendered last, that frame's number, and that
  // write once joined.
  std::unique_ptr<FrameWrite> writing_;
  std::uint32_t written_ = 0;
  const FrameWrite* UMBRA_NULLABLE joined_ = nullptr;
  // The figures the render nodes sent, until their frames' reports take
  // them; the frame rendered last, until reported; the reports so far.
  FrameBook book_;
  std::optional<PendingReport> pending_;
  std::vector<FrameReport> reports_;
  // When the run started, which the frames' ends count from.
  std::chrono::steady_clock::time_point start_ =
      std::chrono::steady_clock::now();
  // What a frame's loop does between two rounds: Settled.
  Settle settle_;
  // Whether a cancel is pending, from frame to frame; its prompt goes as
  // the run ends.
  CancelConfirmation confirmation_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
