// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run on the coordinator node: all its frames, one after another.
// src/coordinator/run/coordinator_node.cc prepares the run, and hands it over
// here. This file decides what happens between two frames, and as the run ends.
// frame_run.h runs one frame, frame_write.h writes one, and
// include/umbra/coordinator/run/frame_report.h is the report of one. The order
// of it all is in src/coordinator/run/run.cc.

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

// What the run needs from its stage. All of it is read before the run begins,
// and the stage is closed then.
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

// Where a run starts: `frame` is the index of the first frame to render. For a
// run that resumes, `resumed` holds what the checkpoint has of that frame.
struct RunStartAt {
  base::quantity::FrameIndex frame;
  std::optional<checkpoint::CheckpointFrame> resumed;
};

// The report of a frame that is not made yet, with what it needs: what is known
// of the frame so far, when the frame was announced, and the meter that has
// measured the coordinator node's machine since then.
struct PendingReport {
  FrameReport report;
  base::machine::SystemMeter meter;
  std::chrono::steady_clock::time_point announced;
};

// Whether a frame is reported although figures of render nodes may be missing.
enum class Force : std::uint8_t { kNo, kYes };

// A run of `request`. Each frame goes through four steps:
//
// 1. The run announces the frame, once every pass of the frame before is
//    folded.
// 2. It hands out the passes and folds the films (FrameRun).
// 3. It denoises and writes the frame, while the next one renders (FrameWrite).
// 4. It reports the frame, once it is written and the figures of the render
//    nodes are in.
class Run {
 public:
  // The run of `request`:
  // - `read` is what was read of its stage;
  // - the render nodes of `members` render it;
  // - `product_films` holds the product film of each product;
  // - `clock` times it;
  // - it starts at `from`;
  // - `checkpoints` writes its checkpoints, or is null for none;
  // - `confirmation` confirms its cancel. One may be pending already.
  // `request`, `read`, `members`, `clock` and `confirmation` outlive the run.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const StageRead& read UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<contract::film::ProductFilm> product_films,
      const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      RunStartAt from, std::unique_ptr<Checkpoints> checkpoints,
      CancelConfirmation& confirmation UMBRA_LIFETIME_CAPTURE_BY_THIS)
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
        settle_([this] { return Settled(); }),
        confirmation_(&confirmation) {}

  // Renders every frame. Then ends the run for the render nodes, waits for
  // their figures of the last frame, reports it, and closes the connections.
  // When the run is asked to stop, it suspends or cancels instead. The
  // checkpoint of a run that completes or is cancelled is deleted.
  [[nodiscard]] std::expected<RunFigures, base::core::Error> Render();

 private:
  // Deletes the checkpoint, unless the run was suspended or failed, as
  // `rendered` says. Puts the figures of the checkpoints in `figures`. Fails
  // when the checkpoint cannot be deleted.
  [[nodiscard]] std::expected<void, base::core::Error> EndCheckpoints(
      const std::expected<checkpoint::RunStop, base::core::Error>& rendered,
      RunFigures& figures);

  // Renders and writes every frame, from the first one to render. Adds the
  // figures of the products to `figures`, and reports every frame but the last.
  // Returns how the run stopped: kNone when every frame is written.
  [[nodiscard]] std::expected<checkpoint::RunStop, base::core::Error> RenderAll(
      RunFigures& figures);

  // The state of each product of frame `frame`. In the frame that the run
  // resumes at, they go on from the checkpoint. Fails as ProductFramesOf and
  // Resume do.
  [[nodiscard]] std::expected<std::vector<std::unique_ptr<ProductFrameState>>,
                              base::core::Error>
  ProductFramesOfFrame(base::quantity::FrameIndex frame);

  // Makes `product_frames`, those of frame `frame`, go on from the checkpoint,
  // if that is the frame that the run resumes at. Fails as Resume does.
  [[nodiscard]] std::expected<void, base::core::Error> ResumeFrame(
      base::quantity::FrameIndex frame,
      std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // Suspends the run at frame `frame`, of `product_frames`: writes the
  // checkpoint, if the run has any. Every render node is gone by then, and the
  // frame before is written. Returns kSuspend, or the error of the write.
  [[nodiscard]] std::expected<checkpoint::RunStop, base::core::Error> Suspend(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // Gives the run up at frame `frame`, of `product_frames`, since no render
  // node is left, for `why`. Writes the checkpoint first, if the run has any,
  // so that the run can resume. The frame before is written by then. Returns
  // the error of the run: `why`, with where the checkpoint is, or why it could
  // not be written.
  [[nodiscard]] base::core::Error Abandon(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
      const base::core::Error& why);

  // How a frame ended, why the run has no render node left if that is the
  // reason, and the report of the frame so far.
  struct FrameRan {
    FrameEnd end = FrameEnd::kRendered;
    std::optional<base::core::Error> why;
    PendingReport pending;
  };

  // Stops the run at frame `frame`, of `product_frames`, which ended early as
  // `ran` says: suspends it, cancels it, or gives it up. The frame before is
  // written by then. Returns how the run stopped, or its error.
  [[nodiscard]] std::expected<checkpoint::RunStop, base::core::Error> Stopped(
      const FrameRan& ran, base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // Handles the frame rendered last when it could not be written, for `why`.
  // Writes the checkpoint of that frame, if the run has any, so that the run
  // resumes at it. What the next frame rendered meanwhile is given up. Returns
  // the error of the run: `why`, with where the checkpoint is, or why it could
  // not be written.
  [[nodiscard]] base::core::Error Unwritten(const base::core::Error& why);

  // Waits for the write under way, if there is one. Then reports its frame,
  // with the figures that are there. Fails as Joined does.
  [[nodiscard]] std::expected<void, base::core::Error> JoinedAndReported(
      RunFigures& figures);

  // Waits for the figures of the last frame, which the render nodes send as the
  // run ends, and reports that frame. Waits at most kSilence, by the run's
  // clock.
  [[nodiscard]] std::expected<void, base::core::Error> AwaitLastFigures();

  // Keeps the figures that `received`, from `member`, may carry. They come in
  // kFigures, or in the kBye of a render node that leaves. Logs a leave
  // (LogLeave), and takes that render node out of the run.
  void KeepFigures(Member& member,
                   const network::transport::Received& received);

  // What the run does between two rounds of a frame. When the write of the
  // frame before has failed, it fails with the write's error, which ends the
  // frame that renders meanwhile. Otherwise it reports the frame before, once
  // that is over.
  [[nodiscard]] std::expected<void, base::core::Error> Settled();

  // Reports the frame that rendered last, if that is not done yet. It does so
  // once the frame is written, and every render node of it that is still in the
  // run has sent its figures. With `force`, it does not wait for figures. The
  // write has not failed (Settled, Joined).
  [[nodiscard]] std::expected<void, base::core::Error> SettleReport(
      Force force);

  // Whether the figures of the frame of `report` are in, of every render node
  // of it that is still in the run. One that is gone sends no more.
  [[nodiscard]] bool HasAllFigures(const FrameReport& report) const;

  // Logs at info what the run's end says: the cluster map, then the
  // findings of the hints.
  void LogRunEnd() const;

  // Logs at info the cluster map of the frames reported
  // (include/umbra/coordinator/run/cluster_map.h). Logs nothing when there are
  // none.
  void LogClusterMap() const;

  // Logs at info the hints of all the frames. A hint that several frames gave
  // is logged once, with the figures of the first.
  void LogFindings() const;

  // Whether `hint` is the same finding as one of `logged`.
  [[nodiscard]] static bool IsLogged(
      const std::vector<contract::metric::Hint>& logged,
      const contract::metric::Hint& hint);

  // The report of frame `frame`, of `product_frames`, as far as it is known
  // when the frame is announced.
  [[nodiscard]] PendingReport PendingOf(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
      const;

  // Announces frame `frame`, of `product_frames`, and runs it until it ends.
  // `previous` says which product films the write of the frame before still
  // holds. Returns how the frame ended, with its report so far.
  [[nodiscard]] std::expected<FrameRan, base::core::Error> RunFrame(
      base::quantity::FrameIndex frame,
      std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
      const FilmRelease& previous);

  // Starts to write `product_frames`, those of frame `frame`, with every pass
  // folded.
  [[nodiscard]] std::unique_ptr<FrameWrite> WriteOf(
      base::quantity::FrameIndex frame,
      std::vector<std::unique_ptr<ProductFrameState>> product_frames);

  // Waits for the write under way, if there is one, to end. Adds the figures of
  // its products to `figures`. The write object stays, since the report of its
  // frame reads it. Fails when the frame could not be written, as Unwritten
  // says.
  [[nodiscard]] std::expected<void, base::core::Error> Joined(
      RunFigures& figures);

  // Gives each of `product_frames` its line "Rendering <file>", and the
  // progress that counts into it. A product that goes on from a checkpoint
  // starts with the passes of the checkpoint.
  static void BeginProgress(
      std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

  // The announcement of frame `frame`. It names the products of
  // `product_frames` by the paths of their prims.
  [[nodiscard]] network::protocol::FrameAnnouncement AnnouncementOf(
      base::quantity::FrameIndex frame,
      const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
      const;

  // Sends `announced` to every render node in the run. Until a render node
  // commits the frame, nobody knows which of its devices have room for it.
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
  // The write of the frame rendered last, with that frame's number. `joined_`
  // points at the write once its thread has been waited for.
  std::unique_ptr<FrameWrite> writing_;
  base::quantity::FrameIndex written_;
  const FrameWrite* UMBRA_NULLABLE joined_ = nullptr;
  // What the reports need: the figures that the render nodes sent, the frame
  // rendered last until it is reported, and the reports made so far.
  FrameBook book_;
  std::optional<PendingReport> pending_;
  std::vector<FrameReport> reports_;
  // When the run started, which the frames' ends count from.
  std::chrono::steady_clock::time_point start_ =
      std::chrono::steady_clock::now();
  // Settled, as the rounds of a frame call it.
  Settle settle_;
  // Whether a cancel is pending. It lasts from frame to frame.
  CancelConfirmation* confirmation_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
