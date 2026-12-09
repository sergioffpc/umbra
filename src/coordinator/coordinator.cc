// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator runs a distributed render. What it does, and why a
// fold of the partial films is the image of every pass rendered, is in
// include/umbra/coordinator/coordinator.h.
//
// 0. Start accepting render nodes (Members, members.h) before anything
//    slow: each that connects is greeted at once, and waits for its run,
//    so that none gives up on a welcome while the stage opens and is read.
// 1. Open the stage, with every payload loaded as a render node loads it,
//    and read all the run needs of it (StageRead): the RenderSettings prim
//    the render uses, the products of the settings at every frame's time
//    code, its timeCodesPerSecond, and its identity, the digests of the
//    layers it used and its value clips name, read as the render delegate
//    reads a render node's (ext::usd::UsedLayersOf), and of the color
//    configuration. Then close it: the coordinator holds no composed scene
//    while its render nodes, the one on its own machine among them, hold
//    theirs.
// 2. Reserve each product's two films (FilmFold) for its largest frame,
//    from the products read: the floats of the planes of the vars a device
//    renders, as the render delegate lays them out (render::LayoutOf,
//    device::PlanFilm; ProductFilm, product_film.h).
// 3. Begin the run among the render nodes: each that connected, or
//    connects, is sent the run, with the frame in progress, and its join is
//    accepted when its identity is the coordinator's, refused otherwise.
//    Without a cluster, a run with no render node in it or joining fails
//    once the one it counts on has ended (RunRequest::awaited).
// 4. For each frame (FrameRun, frame_run.h, which owns 4 to 4c): take the
//    products read of it in 1, and give each a film, a ledger of passes and
//    a progress line. Announce the frame with its
//    products' paths to every render node, and to each as it is accepted,
//    then answer each block request, whichever render node's, from the oldest
//    product with passes to hand out, returned passes first, a block sized by
//    the render node's rate on the product and its T, which the block carries,
//    or of one pass per device that fit the frame (kCommitted) without a rate;
//    a request the frame has none left for waits. Let each film due go once its
//    product's films are free (kFilmReady, kFilmSend), and fold it chunk by
//    chunk as it arrives, timing the folds; once whole, its passes are no more
//    its render node's to hold, and the rate is measured from it, and its cost,
//    from its grant to now, with the time its folds took. Once a product holds
//    every pass, send every render node an empty block of it, which ends that
//    product alone, and one that joined later as it asks, and answer the
//    requests that waited. Until every product holds every pass. Rates carry
//    from frame to frame. A product's films start on the frame only once the
//    frame before's write has freed them (FilmRelease): until then its films
//    due wait, and the loop looks again at each round. Count each heartbeat's
//    finished passes and each film folded into the product frame's progress,
//    and show the oldest product frame not yet whole: its line and, on the
//    display, its film, copied after each fold.
// 4a. Choose each render node's T (film_interval.h) as one of its films
//    changes its cost, and every render node's as one joins or leaves the
//    run; log at debug each T that changes.
// 4b. At each round, Members loses the render nodes that are silent and
//    those whose connection closed. A render node heard is not judged by
//    its films: a device that fails makes it leave, and one slow to render
//    is waited for. A render node lost, or that leaves (kLeave), is
//    removed: the passes it held return to their ledgers, its film arriving
//    is dropped and the next film let go, its unsent passes leave the
//    progress, and the requests that waited are answered again. Without a
//    render node left, wait for one with a cluster, fail without.
// 4c. Once every render node in the run, none joining, has committed the
//    frame and none has a device it fits, fail the run, naming the frame:
//    none of them would ask for a pass of it.
// 5. Once every product of the frame holds every pass, wait for the frame
//    before's write to end, then write this frame on a thread of its own
//    (FrameWrite, frame_write.h) while the next frame is announced and
//    renders: denoise each product that asks for it, write its file, and
//    free its films. A product that cannot be written ends the write there,
//    its films and those of the products after it still held: the loop
//    finds it at its next round, reports no such frame, writes the
//    checkpoint of that frame (FrameWrite::CheckpointOfFailed) and fails
//    the run.
// 6. Keep the figures each render node sends of each frame (kFigures, or
//    with a clean kLeave; FrameBook), and what the coordinator measured of
//    each over the frame (FrameRun, frame_run.h): the passes and films
//    folded, the bytes received, the rate, the passes returned, and whether
//    it was lost or left. Once a frame's write has ended and every render
//    node of it still in the run has sent its figures, which the loop looks
//    at each round, or at the latest once the next frame has rendered,
//    report the frame (FrameReport): its summary line, its hints, and the
//    request's frame_ended.
// 7. Once the last write has ended, end the run (kEnd) for every render
//    node accepted, wait for their figures of the last frame, at most
//    kSilence of the clock, report it, log the cluster map
//    (include/umbra/coordinator/cluster_map.h), then each finding of the
//    run's hints once, and close every connection.

#include "umbra/coordinator/coordinator.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "frame_run.h"
#include "frame_write.h"
#include "members.h"
#include "product_film.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/cancel_confirmation.h"
#include "umbra/coordinator/cluster_map.h"
#include "umbra/coordinator/film_fold.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/coordinator/product_progress.h"
#include "umbra/coordinator/products.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/usd/scene.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/hints.h"
#include "umbra/render/peak_rss.h"
#include "umbra/render/render_product.h"
#include "umbra/render/stage_identity.h"
#include "umbra/resume/checkpoint_file.h"
#include "umbra/resume/resume.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The number a product frame's progress counts the passes of the
// checkpoint it resumes from under: no render node's, which number from 1.
constexpr std::uint32_t kCheckpointNode = 0;

// The path of the RenderSettings prim the run renders with, `given` or the
// stage's, as ext::usd::SettingsPathOf finds it. Unlike it, fails with
// kInvalidArgument and render::kNoSettingsMessage when neither names one.
std::expected<std::string, Error> RunSettingsPath(const ext::usd::Scene& stage,
                                                  std::string_view given) {
  return stage.SettingsPath(given).and_then(
      [](std::optional<std::string> path) -> std::expected<std::string, Error> {
        if (!path.has_value()) {
          return std::unexpected(
              Error(ErrorCode::kInvalidArgument,
                    std::string(render::kNoSettingsMessage)));
        }
        return *std::move(path);
      });
}

// The products of the frame at `time_code`, frame `frame` of `request`,
// whose RenderSettings prim on `stage` is at `settings`; fails as reading
// the settings or ProductsOf does.
std::expected<std::vector<render::RenderProduct>, Error> FrameProductsOf(
    const ext::usd::Scene& stage, const std::string& settings,
    const RunRequest& request, std::uint32_t frame) {
  const std::optional<double> time_code = request.frames.at(frame);
  return stage.ReadSettings(settings, time_code, render::kSamplesPerPixelName)
      .and_then([&](const ext::usd::SettingsPrim& read) {
        return ProductsOf(read, {
                                    .scene = request.scene,
                                    .directory = request.directory,
                                    .frame = time_code,
                                });
      });
}

// Reserves the two films of each product of the run, for its largest
// frame over every frame of the run: `products` are those of each frame,
// as StageRead holds them, by their index, a product that some frames lack
// included. Logs the memory reserved at info. Fails as FilmsOf does, and
// with kOutOfRange when the memory cannot be had.
std::expected<std::vector<FilmFold>, Error> ReserveFilms(
    const std::vector<std::vector<render::RenderProduct>>& products) {
  std::vector<std::uint64_t> largest;
  for (std::size_t frame = 0; frame < products.size(); ++frame) {
    const auto films =
        FilmsOf(products.at(frame), static_cast<std::uint32_t>(frame));
    if (!films.has_value()) {
      return std::unexpected(films.error());
    }
    largest.resize(std::max(largest.size(), films->size()), 0);
    for (std::size_t index = 0; index < films->size(); ++index) {
      largest.at(index) =
          std::max(largest.at(index), films->at(index)->layout.floats);
    }
  }
  std::vector<FilmFold> folds;
  std::uint64_t bytes = 0;
  for (const std::uint64_t floats : largest) {
    auto fold = FilmFold::Reserve(floats);
    if (!fold.has_value()) {
      return std::unexpected(
          Error(fold.error().code(),
                std::format("cannot reserve the films of the render: {}",
                            fold.error().message())));
    }
    bytes += fold->reserved_bytes();
    folds.push_back(*std::move(fold));
  }
  UMBRA_LOG_INFO(kCluster, "Reserved {} for the films of {} {}",
                 core::FormatBytes(bytes), folds.size(),
                 folds.size() == 1 ? "product" : "products");
  return folds;
}

// The identity of `stage`, which a render node's must match: see
// include/umbra/render/stage_identity.h. Its layers are read as a render
// node's delegate reads its own (ext::usd::UsedLayersOf).
std::expected<render::StageIdentity, Error> IdentityOfStage(
    const ext::usd::Scene& stage) {
  std::vector<render::LayerSource> sources;
  for (ext::usd::UsedLayer& layer : stage.UsedLayers()) {
    sources.push_back({
        .identifier = std::move(layer.identifier),
        .file = std::move(layer.file),
        .text = std::move(layer.text),
    });
  }
  return render::IdentityOf(sources);
}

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

// Opens the stage of `request`, every payload loaded as a render node loads
// it, so that its identity digests the layers a render node's does, reads
// what the run needs of it, and closes it. Fails as opening the stage,
// RunSettingsPath, FrameProductsOf and IdentityOfStage do.
std::expected<StageRead, Error> ReadStage(const RunRequest& request) {
  const auto stage = ext::usd::Scene::Open(request.scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  StageRead read;
  auto settings = RunSettingsPath(*stage, request.settings);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  read.settings = *std::move(settings);
  for (std::size_t frame = 0; frame < request.frames.size(); ++frame) {
    auto products = FrameProductsOf(*stage, read.settings, request,
                                    static_cast<std::uint32_t>(frame));
    if (!products.has_value()) {
      return std::unexpected(products.error());
    }
    read.products.push_back(*std::move(products));
  }
  read.time_codes_per_second = stage->time_codes_per_second();
  auto identity = IdentityOfStage(*stage);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  read.identity = *std::move(identity);
  return read;
}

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
  // The run of `request`, of what `read` holds of its stage, rendered by
  // the render nodes of `members`, its films' rates
  // timed by `clock`; all outlive it. The films of the products are
  // `folds`, reserved for the run. It starts at `from`, and writes its
  // checkpoints with `checkpoints`, if any.
  // NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
  Run(const RunRequest& request UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const StageRead& read UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<FilmFold> folds,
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
  [[nodiscard]] std::expected<RunFigures, Error> Render() {
    RunFigures figures;
    for (const FilmFold& fold : folds_) {
      figures.film_bytes.push_back(fold.reserved_bytes());
    }
    auto rendered = RenderAll(figures);
    if (rendered.has_value()) {
      members_->End();
      if (auto last = AwaitLastFigures(); !last.has_value()) {
        rendered = std::unexpected(last.error());
      }
    }
    members_->Close();
    if (auto ended = EndCheckpoints(rendered, figures); !ended.has_value()) {
      return std::unexpected(ended.error());
    }
    if (!rendered.has_value()) {
      return std::unexpected(rendered.error());
    }
    figures.stopped = *rendered;
    LogRunEnd();
    for (const Member* const member : members_->accepted()) {
      figures.render_nodes.push_back(member->figures);
    }
    figures.turned_away = members_->turned_away();
    figures.frames = std::move(reports_);
    return figures;
  }

 private:
  // Ends the run's checkpoints, if any, once it ended as `rendered` says:
  // deletes the checkpoint of a run that completed or was cancelled, and
  // keeps their figures in `figures`. Fails as the removal does.
  [[nodiscard]] std::expected<void, Error> EndCheckpoints(
      const std::expected<render::RunStop, Error>& rendered,
      RunFigures& figures) {
    if (checkpoints_ == nullptr) {
      return {};
    }
    if (rendered.has_value() && *rendered != render::RunStop::kSuspend) {
      if (auto removed = checkpoints_->Remove(); !removed.has_value()) {
        return removed;
      }
    }
    figures.checkpoints = checkpoints_->Statistics();
    return {};
  }

  // Renders and writes every frame from the first to render, each frame's
  // products' figures into `figures`, each frame reported but the last;
  // the last write has ended when it returns. Gives how the run stopped:
  // kNone when every frame is written.
  [[nodiscard]] std::expected<render::RunStop, Error> RenderAll(
      RunFigures& figures) {
    const FilmRelease none;
    for (std::size_t index = from_.frame; index < request_->frames.size();
         ++index) {
      const auto frame = static_cast<std::uint32_t>(index);
      auto films = FilmsOfFrame(frame);
      if (!films.has_value()) {
        // The frame's error comes first.
        [[maybe_unused]] const auto joined = Joined(figures);
        return std::unexpected(films.error());
      }
      auto ran = RunFrame(frame, *films,
                          writing_ != nullptr ? writing_->release() : none);
      // Every film of the frame before is free once the frame has
      // rendered, or stopped: its write has ended, or ends now; it is
      // reported then, its figures in or not.
      if (auto joined = JoinedAndReported(figures); !joined.has_value()) {
        return std::unexpected(joined.error());
      }
      if (!ran.has_value()) {
        return std::unexpected(ran.error());
      }
      if (ran->end != FrameEnd::kRendered) {
        return Stopped(*ran, frame, *films);
      }
      pending_ = std::move(ran->pending);
      writing_ = WriteOf(frame, *std::move(films));
    }
    if (auto joined = Joined(figures); !joined.has_value()) {
      return std::unexpected(joined.error());
    }
    return render::RunStop::kNone;
  }

  // The films of the products of frame `frame`, resumed from the
  // checkpoint's when the frame is its frame in progress; fails as
  // FilmsOf and ResumeFrame do.
  [[nodiscard]] std::expected<std::vector<std::unique_ptr<ProductFilm>>, Error>
  FilmsOfFrame(std::uint32_t frame) {
    auto films = FilmsOf(read_->products.at(frame), frame);
    if (!films.has_value()) {
      return films;
    }
    if (auto resumed = ResumeFrame(frame, *films); !resumed.has_value()) {
      return std::unexpected(resumed.error());
    }
    return films;
  }

  // Has the product frames of `films`, frame `frame`'s, resume from the
  // checkpoint's, when the run resumes and the frame is its frame in
  // progress. Fails as Resume does.
  [[nodiscard]] std::expected<void, Error> ResumeFrame(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>>& films) {
    if (!from_.resumed.has_value() || frame != from_.frame) {
      return {};
    }
    const render::CheckpointFrame& resumed = *from_.resumed;
    const std::size_t products =
        std::min(films.size(), resumed.products.size());
    for (std::size_t index = 0; index < products; ++index) {
      if (auto taken = Resume(*films.at(index), resumed.products.at(index));
          !taken.has_value()) {
        return taken;
      }
    }
    return {};
  }

  // The run is suspended at frame `frame`, of `films`, every render node
  // gone, the frame before written: writes the checkpoint of the frame,
  // when the run has checkpoints. Gives kSuspend; fails as the write does.
  [[nodiscard]] std::expected<render::RunStop, Error> Suspend(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) {
    if (checkpoints_ == nullptr) {
      UMBRA_LOG_INFO(kCluster,
                     "Suspended, with no checkpoint: the frame in progress "
                     "is lost");
      return render::RunStop::kSuspend;
    }
    if (auto written = checkpoints_->WriteNow(
            CheckpointOf(request_->frames.at(frame), films));
        !written.has_value()) {
      return std::unexpected(written.error());
    }
    UMBRA_LOG_INFO(kCluster,
                   "Suspended: the checkpoint is {}; running the same "
                   "command again resumes the run",
                   checkpoints_->path());
    return render::RunStop::kSuspend;
  }

  // The run has no render node left at frame `frame`, of `films`, for
  // `why`, without a cluster to wait for another, the frame before
  // written: writes the checkpoint of the frame, when the run has
  // checkpoints, so that it resumes. Gives the run's error: `why`, saying
  // where the checkpoint is, or why it could not be written.
  [[nodiscard]] Error Abandon(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films,
      const Error& why) {
    if (checkpoints_ == nullptr) {
      return why;
    }
    if (auto written = checkpoints_->WriteNow(
            CheckpointOf(request_->frames.at(frame), films));
        !written.has_value()) {
      return {why.code(),
              std::format("{}; and its checkpoint could not be written: {}",
                          why.message(), written.error().message())};
    }
    return {why.code(),
            std::format("{}; the run resumes from its checkpoint, {}",
                        why.message(), checkpoints_->path())};
  }

  // How a frame's hand-out ended: as FrameRun gives it, with why the run
  // has no render node left, when it is abandoned, and the frame's report
  // so far, to be finished once it is written.
  struct FrameRan {
    FrameEnd end = FrameEnd::kRendered;
    std::optional<Error> why;
    PendingReport pending;
  };

  // The run stops at frame `frame`, of `films`, as `ran` says, the frame
  // before written: suspended, cancelled, or abandoned. Gives how, or the
  // run's error.
  [[nodiscard]] std::expected<render::RunStop, Error> Stopped(
      const FrameRan& ran, std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) {
    switch (ran.end) {
      case FrameEnd::kSuspended:
        return Suspend(frame, films);
      case FrameEnd::kCancelled:
        UMBRA_LOG_INFO(kCluster,
                       "Cancelled: the frame in progress is not written, "
                       "and the frames written before it stay");
        return render::RunStop::kCancel;
      case FrameEnd::kAbandoned:
      case FrameEnd::kRendered:
        break;
    }
    return std::unexpected(
        Abandon(frame, films,
                ran.why.value_or(Error(ErrorCode::kInternal,
                                       "the run stopped for no reason"))));
  }

  // The frame rendered last could not be written, for `why`: writes the
  // checkpoint of that frame, when the run has checkpoints, so that the
  // run resumes at it and no later frame's checkpoint leaves it behind.
  // What the frame after it rendered meanwhile is given up. Gives the run's
  // error: `why`, saying where the checkpoint is, or why it could not be
  // written.
  [[nodiscard]] Error Unwritten(const Error& why) {
    if (checkpoints_ == nullptr) {
      return why;
    }
    if (auto kept = checkpoints_->WriteNow(
            writing_->CheckpointOfFailed(request_->frames.at(written_)));
        !kept.has_value()) {
      return {why.code(),
              std::format("{}; and its checkpoint could not be written: {}",
                          why.message(), kept.error().message())};
    }
    return {why.code(),
            std::format("{}; the run resumes from its checkpoint, {}",
                        why.message(), checkpoints_->path())};
  }

  // Waits for the write under way, if any, as Joined does, and reports
  // its frame, its figures in or not; fails as either does.
  [[nodiscard]] std::expected<void, Error> JoinedAndReported(
      RunFigures& figures) {
    if (auto joined = Joined(figures); !joined.has_value()) {
      return joined;
    }
    return SettleReport(Force::kYes);
  }

  // Waits for the render nodes' figures of the last frame, which they send
  // as the run ends, at most kSilence of the clock that judges a render
  // node silent, then reports it.
  [[nodiscard]] std::expected<void, Error> AwaitLastFigures() {
    const remote::Clock& clock = *pace_.clock;
    const auto until = clock() + remote::kSilence;
    while (pending_.has_value() && members_->HasLive() && clock() < until) {
      if (auto settled = SettleReport(Force::kNo); !settled.has_value()) {
        return settled;
      }
      const auto event = members_->Next();
      if (!event.has_value()) {
        break;
      }
      if (event->kind == MemberEvent::Kind::kLost) {
        members_->Remove(*event->member);
      } else if (event->kind == MemberEvent::Kind::kMessage) {
        KeepFigures(*event->member, event->received);
      }
    }
    return SettleReport(Force::kYes);
  }

  // Keeps the figures `received` carries from `member`, if any: kFigures,
  // or a clean kLeave, after which it is gone.
  void KeepFigures(Member& member, const cluster::Received& received) {
    if (received.kind == MessageKind::kFigures) {
      if (auto figures = remote::ReadFigures(received.payload)) {
        book_.Keep(member.figures.number, *std::move(figures));
      }
    } else if (received.kind == MessageKind::kLeave) {
      if (auto left = remote::ReadLeave(received.payload);
          left.has_value() && left->figures.has_value()) {
        book_.Keep(member.figures.number, *std::move(left->figures));
      }
      members_->Remove(member);
    }
  }

  // What the run does between two rounds of a frame's loop. A frame whose
  // write has failed is not written, so it is not reported: fails then,
  // with the write's error, which ends the frame that renders meanwhile,
  // and the run, whose error Joined gives. Reports the frame that rendered
  // last otherwise, once it is over, as SettleReport does.
  [[nodiscard]] std::expected<void, Error> Settled() {
    if (writing_ != nullptr && writing_->IsDone()) {
      if (const std::optional<Error> failure = writing_->failure()) {
        return std::unexpected(*failure);
      }
    }
    return SettleReport(Force::kNo);
  }

  // Reports the frame that rendered last, if it is not yet, once its write
  // has ended and every render node of it still in the run has sent its
  // figures; with kYes, its write joined, even though some are missing.
  // Its write did not fail (Settled, Joined): a frame that could not be
  // written is never reported. Fails as the request's frame_ended may not:
  // never.
  [[nodiscard]] std::expected<void, Error> SettleReport(Force force) {
    if (!pending_.has_value() || writing_ == nullptr) {
      return {};
    }
    if (force == Force::kNo &&
        (!writing_->IsDone() || !HasAllFigures(pending_->report))) {
      return {};
    }
    FrameReport report = std::move(pending_->report);
    const PendingReport& pending = *pending_;
    report.products = writing_->reports();
    report.time = writing_->ended() - pending.announced;
    report.end = writing_->ended() - start_;
    for (RenderNodeFrame& node : report.render_nodes) {
      if (node.lost == RenderNodeFrame::Lost::kNo) {
        node.figures = book_.Take(report.frame, node.number);
      }
    }
    report.peak_rss_bytes = render::PeakRssBytes();
    report.system = pending.meter.Read();
    report.hints = ReportHints(report);
    pending_.reset();
    UMBRA_LOG_INFO(kCluster, "{}", SummaryLine(report));
    if (request_->frame_ended) {
      request_->frame_ended(report);
    }
    reports_.push_back(std::move(report));
    return {};
  }

  // Whether every render node of `report` still in the run has sent its
  // figures of the frame: those lost or gone send none, but for a clean
  // leave's, sent with it.
  [[nodiscard]] bool HasAllFigures(const FrameReport& report) const {
    return std::ranges::all_of(
        report.render_nodes, [&](const RenderNodeFrame& node) {
          return !node.gone.empty() || members_->Find(node.number) == nullptr ||
                 book_.Has(report.frame, node.number);
        });
  }

  // Logs what the run's end says at info: the cluster map, then the
  // findings of its hints.
  void LogRunEnd() const {
    LogClusterMap();
    LogFindings();
  }

  // Logs the cluster map of the frames reported at info, in one message,
  // after the last frame's summary line; nothing when none was.
  void LogClusterMap() const {
    if (!reports_.empty()) {
      UMBRA_LOG_INFO(kCluster, "{}", ClusterMapText(ClusterMapOf(reports_)));
    }
  }

  // Logs at info each finding the frames' hints fired, once, as the first
  // frame to fire it measured it.
  void LogFindings() const {
    std::vector<render::Hint> logged;
    for (const FrameReport& report : reports_) {
      std::ranges::copy_if(report.hints, std::back_inserter(logged),
                           [&logged](const render::Hint& hint) {
                             return !IsLogged(logged, hint);
                           });
    }
    for (const render::Hint& hint : logged) {
      UMBRA_LOG_INFO(kCluster, "{}", render::HintLine(hint));
    }
  }

  // Whether `hint` is the same finding as one of `logged`.
  [[nodiscard]] static bool IsLogged(const std::vector<render::Hint>& logged,
                                     const render::Hint& hint) {
    return std::ranges::any_of(logged, [&](const render::Hint& other) {
      return render::IsSameFinding(hint, other);
    });
  }

  // The report of frame `frame`, of `films`, as it is announced: its
  // number, its time code, the run's count of frames and the file systems
  // its products are written to.
  [[nodiscard]] PendingReport PendingOf(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) const {
    PendingReport pending{
        .report = {},
        .meter = {},
        .announced = std::chrono::steady_clock::now(),
    };
    pending.report.frame = frame;
    pending.report.time_code = request_->frames.at(frame);
    pending.report.run_frames = request_->frames.size();
    for (const std::unique_ptr<ProductFilm>& film : films) {
      pending.report.product_file_systems.emplace_back(
          core::NetworkFileSystemOf(film->product.file));
    }
    return pending;
  }

  // Announces frame `frame`, of `films`, and hands it out and folds it
  // until every product holds every pass, its products' films started as
  // `previous`, the frame before's write, frees them, or until the run
  // stops; gives how it ended, with its report so far.
  [[nodiscard]] std::expected<FrameRan, Error> RunFrame(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>>& films,
      const FilmRelease& previous) {
    PendingReport pending = PendingOf(frame, films);
    BeginProgress(films);
    const remote::FrameAnnouncement announced = AnnouncementOf(frame, films);
    members_->SetCurrentFrame(frame);
    Announce(announced);
    FrameRun run(announced, *members_, films,
                 {
                     .folds = &folds_,
                     .previous = &previous,
                     .pace = &pace_,
                     .cluster = request_->cluster,
                     .awaited = &request_->awaited,
                     .control = request_->control,
                     .confirmation = &confirmation_,
                     .checkpoints = checkpoints_.get(),
                     .book = &book_,
                     .settle = &settle_,
                 },
                 request_->display);
    const auto ended = run.Run();
    if (!ended.has_value()) {
      return std::unexpected(ended.error());
    }
    pending.report.render =
        std::chrono::steady_clock::now() - pending.announced;
    pending.report.render_nodes = run.Result();
    return FrameRan{
        .end = *ended,
        .why = run.abandoned(),
        .pending = std::move(pending),
    };
  }

  // The write of `films`, frame `frame`'s, folded whole, started.
  [[nodiscard]] std::unique_ptr<FrameWrite> WriteOf(
      std::uint32_t frame, std::vector<std::unique_ptr<ProductFilm>> films) {
    written_ = frame;
    return std::make_unique<FrameWrite>(
        WrittenFrame{
            .frame = frame,
            .time_code = request_->frames.at(frame),
            .time_codes_per_second = read_->time_codes_per_second,
        },
        std::move(films), denoiser_, request_->writing);
  }

  // Waits for the write under way, if any, to end, and adds its products'
  // figures to `figures`; it stays, done, for the frame's report. Fails
  // when the frame could not be written, as Unwritten says.
  [[nodiscard]] std::expected<void, Error> Joined(RunFigures& figures) {
    if (writing_ == nullptr || joined_ == writing_.get()) {
      return {};
    }
    joined_ = writing_.get();
    auto written = writing_->Join();
    if (!written.has_value()) {
      return std::unexpected(Unwritten(written.error()));
    }
    figures.products.insert(figures.products.end(), written->begin(),
                            written->end());
    return {};
  }

  // Gives each of `films`, a frame's products, its "Rendering <file>"
  // line, shown in its turn, and the progress that counts into it, which
  // starts from the passes of the checkpoint it resumes from, if any.
  static void BeginProgress(std::vector<std::unique_ptr<ProductFilm>>& films) {
    for (const std::unique_ptr<ProductFilm>& film : films) {
      film->phase = std::make_unique<core::ProgressPhase>(
          std::format("Rendering {}", film->product.file), "spp",
          film->product.samples_per_pixel, core::ProgressRate::kShown,
          core::ProgressLine::kLater);
      film->progress = ProductProgress(film->phase.get());
      if (film->resumed != nullptr) {
        film->progress.Folded(kCheckpointNode, film->resumed->ranges.passes());
      }
    }
  }

  // The announcement of frame `frame`, whose products are those of
  // `films`, by their prims' paths.
  [[nodiscard]] remote::FrameAnnouncement AnnouncementOf(
      std::uint32_t frame,
      const std::vector<std::unique_ptr<ProductFilm>>& films) const {
    remote::FrameAnnouncement announced{
        .frame = frame,
        .time_code = request_->frames.at(frame),
        .products = {},
    };
    for (const std::unique_ptr<ProductFilm>& film : films) {
      announced.products.push_back(film->product.path);
    }
    return announced;
  }

  // Announces `announced` to every render node in the run, whose devices
  // that fit it are not known until it commits it. One the announcement
  // does not reach is lost, as the frame's run finds.
  void Announce(const remote::FrameAnnouncement& announced) const {
    for (Member* const member : members_->accepted()) {
      if (member->IsLive()) {
        member->fit.reset();
        members_->Send(*member, announced);
      }
    }
  }

  const RunRequest* request_;
  // What the run read of its stage, which is closed.
  const StageRead* read_;
  Members* members_;
  // The two films of each product, by its index, reserved for the run.
  std::vector<FilmFold> folds_;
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

// Where the run of `request`, whose checkpoints are `checkpoints`, and
// which `identity` is, starts: at its first frame, or, when it resumes, at
// its checkpoint's frame, taking up the checkpoint's frame in progress.
// Fails, as NotResumable, when the checkpoint cannot be read, is not of
// this run, or its frame is not among the run's.
std::expected<RunStartAt, Error> StartOf(
    const RunRequest& request, const RunCheckpoints& checkpoints,
    const resume::CheckpointIdentity& identity) {
  if (checkpoints.start == RunStart::kNew) {
    return RunStartAt{};
  }
  auto stored = resume::ReadCheckpoint(checkpoints.path);
  if (!stored.has_value()) {
    return std::unexpected(NotResumable(stored.error().message()));
  }
  if (auto same = resume::CheckSameRun(*stored, identity); !same.has_value()) {
    return std::unexpected(NotResumable(same.error().message()));
  }
  const auto first = resume::FirstFrameToRender(
      *stored, request.frames.size(),
      [&request](std::uint64_t index) { return request.frames.at(index); });
  if (!first.has_value()) {
    return std::unexpected(NotResumable(first.error().message()));
  }
  const render::CheckpointFrame& in_progress = stored->frame;
  UMBRA_LOG_INFO(kCluster,
                 "Resuming the run in '{}' from its checkpoint, at {}, which "
                 "holds {}",
                 request.directory,
                 in_progress.frame.has_value()
                     ? std::format("frame {}", *in_progress.frame)
                     : std::string("the default time"),
                 HeldPasses(in_progress));
  return RunStartAt{
      .frame = static_cast<std::uint32_t>(*first),
      .resumed = std::move(stored->frame),
  };
}

// The checkpoints of the run of `request`, whose RenderSettings prim is at
// `settings` and whose stage is `identity`, timed by `clock`, and where the
// run starts, as StartOf gives it; a new run with none when the request
// asks for none. Fails as StartOf does.
std::expected<std::pair<RunStartAt, std::unique_ptr<Checkpoints>>, Error>
CheckpointsOf(const RunRequest& request, const std::string& settings,
              const render::StageIdentity& identity,
              const remote::Clock& clock) {
  if (!request.checkpoints.has_value()) {
    return std::pair(RunStartAt{}, std::unique_ptr<Checkpoints>());
  }
  const RunCheckpoints& asked = *request.checkpoints;
  resume::CheckpointIdentity run{
      .umbra = asked.version,
      .commit = asked.commit,
      .scene = resume::CanonicalScenePath(request.scene),
      .settings = settings,
      .layers = identity.layers,
  };
  auto start = StartOf(request, asked, run);
  if (!start.has_value()) {
    return std::unexpected(start.error());
  }
  return std::pair(*std::move(start),
                   std::make_unique<Checkpoints>(asked.path, std::move(run),
                                                 asked.interval, clock));
}

}  // namespace

std::expected<RunFigures, Error> Coordinate(cluster::Listener& listener,
                                            const RunRequest& request,
                                            const remote::Clock& clock) {
  // Render nodes are greeted from now on, while the stage opens, which may
  // take longer than a render node waits for its welcome: each then waits
  // for its run.
  Members members(listener, clock);
  // The stage is closed once read, before the run begins.
  auto read = ReadStage(request);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  auto folds = ReserveFilms(read->products);
  if (!folds.has_value()) {
    return std::unexpected(folds.error());
  }
  auto started = CheckpointsOf(request, read->settings, read->identity, clock);
  if (!started.has_value()) {
    return std::unexpected(started.error());
  }
  auto& [start, checkpoints] = *started;
  members.Begin(
      {
          .scene = request.scene,
          .settings = read->settings,
          .time_codes = request.frames,
          .current_frame = start.frame,
      },
      read->identity);
  return Run(request, *read, members, *std::move(folds), clock,
             std::move(start), std::move(checkpoints))
      .Render();
}

}  // namespace umbra::coordinator
