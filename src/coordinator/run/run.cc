// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a run renders, writes and reports its frames one after another. See
// src/coordinator/run/run.h for the run. Steps 0 to 3 prepare the run: see
// src/coordinator/run/coordinator_node.cc.
//
// 4. Render each frame (FrameRun, frame_run.h, which owns steps 4 to 4c):
//    a. Take the products read of the frame in step 1. Give each product a
//       film, a ledger of passes and a progress line.
//    b. Announce the frame, with its products' paths, to every render node.
//       Announce it to each render node accepted later as it is accepted.
//    c. Answer each block request, whichever render node sends it. The block
//       comes from the oldest product with passes to hand out, returned
//       passes first. The render node's rate on the product and its T size
//       the block, and the block carries T. Without a rate, the block holds
//       one pass per device that fits the frame (kCommitted). A request
//       waits when the frame has no pass left for it.
//    d. Grant each film due once its product film is free (kFilmReady,
//       kFilmSend). Fold the film chunk by chunk as it arrives, and time
//       the folds.
//    e. Once a film is whole, its passes are no longer its render node's to
//       hold. Measure the rate from the film. Measure the film's cost, from
//       its grant to now, with the time its folds took.
//    f. Once a product holds every pass, send every render node an empty
//       block of it. The empty block ends that product alone. A render node
//       that joins later receives it when it asks. Answer the requests that
//       waited.
//    g. Repeat until every product holds every pass.
//    Rates carry from frame to frame. A product film starts on the frame
//    only once the write of the frame before has freed it (FilmRelease).
//    Until then, the product's films due wait, and the loop looks again at
//    each round. The product frame's progress counts each heartbeat's
//    finished passes and each film folded. The coordinator node shows the
//    oldest product frame not yet whole: its line, and its film on the display,
//    copied after each fold.
// 4a. Choose each render node's T (film_interval.h). Choose it again when
//    one of the render node's films changes its cost. Choose every render
//    node's T again when a render node joins or leaves the run. Log at debug
//    each T that changes.
// 4b. At each round, Members loses the render nodes that are silent, and
//    those whose connection closed. The coordinator node does not judge a
//    render node that is heard by its films. A device that fails makes its
//    render node leave. A render node slow to render is waited for. The
//    coordinator node removes a render node that is lost or leaves (kBye):
//    - the passes it held return to their ledgers;
//    - its film arriving is dropped, and the next film is granted;
//    - its unsent passes leave the progress;
//    - the requests that waited are answered again.
//    When no render node is left, wait for one with a cluster, and fail
//    without one.
// 4c. Fail the run, naming the frame, once every render node in the run has
//    committed the frame and none has a device that fits it. No render node
//    is joining at that point. None of the render nodes would ask for a pass
//    of the frame.
// 5. Write the frame once every product of it holds every pass. First wait
//    for the write of the frame before to end. Then write this frame on a
//    thread of its own (FrameWrite, frame_write.h), while the next frame is
//    announced and renders:
//    a. Denoise each product that asks for it.
//    b. Write the product's file.
//    c. Free the product's films.
//    A product that cannot be written ends the write there. Its films, and
//    those of the products after it, stay held. The loop finds the failure
//    at its next round. It reports no such frame, writes the checkpoint of
//    that frame (FrameWrite::CheckpointOfFailed) and fails the run.
// 6. Keep the figures each render node sends of each frame (FrameBook).
//    They come in kFigures, or with a clean kBye. Keep too what the
//    coordinator node measured of each render node over the frame (FrameRun,
//    frame_run.h). That is the passes and films folded, the bytes received
//    and the rate. It is also the passes returned, and whether the render
//    node was lost or left. Report the
//    frame (FrameReport) once two things hold: its write has ended, and
//    every render node of it still in the run has sent its figures. The
//    loop checks this at each round. At the latest, the report comes once
//    the next frame has rendered. The report is the frame's summary line,
//    its hints, and the request's frame_ended.
// 7. Once the last write has ended, end the run (kEnd) for every render
//    node accepted. Wait for their figures of the last frame, at most
//    kSilence of the clock, and report that frame. Log the cluster map
//    (include/umbra/coordinator/run/cluster_map.h), and then each finding of
//    the run's hints once. Close every connection.

#include "run.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "frame_run.h"
#include "frame_write.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/metric/peak_rss.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/cluster_map.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/coordinator/run/product_progress.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::network::transport::MessageKind;

// Logs the summary of the frame of `report`, then the warning of the
// samples its devices dropped, if they dropped any.
void LogReport(const FrameReport& report) {
  UMBRA_LOG_INFO(kCluster, "{}", SummaryLine(report));
  if (const auto dropped = DroppedSamplesWarning(report)) {
    UMBRA_LOG_WARNING(kCluster, "{}", *dropped);
  }
}

// Adds to `report` the writes of `checkpoints` since the report before,
// and the file system of their file. A run without checkpoints adds none.
void AddCheckpoints(Checkpoints* UMBRA_NULLABLE checkpoints,
                    FrameReport& report) {
  if (checkpoints == nullptr) {
    return;
  }
  report.checkpoints = checkpoints->TakeWrites();
  report.checkpoint_file_system =
      base::machine::FileSystemOf(checkpoints->path());
}

// Ends the line of each product frame of `product_frames` as stopped for
// `why`, before the line that says the run stopped. Left to its
// destructor, a phase would end as failed, after that line.
void StopPhases(
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
    base::diagnostic::PhaseStop why) {
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    if (product_frame->phase != nullptr) {
      product_frame->phase->Stop(why);
    }
  }
}

}  // namespace

std::expected<RunFigures, Error> Run::Render() {
  RunFigures figures;
  for (const contract::film::ProductFilm& product_film : product_films_) {
    figures.film_bytes.push_back(product_film.reserved_bytes());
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

std::expected<void, Error> Run::EndCheckpoints(
    const std::expected<checkpoint::RunStop, Error>& rendered,
    RunFigures& figures) {
  if (checkpoints_ == nullptr) {
    return {};
  }
  if (rendered.has_value() && *rendered != checkpoint::RunStop::kSuspend) {
    if (auto removed = checkpoints_->Remove(); !removed.has_value()) {
      return removed;
    }
  }
  figures.checkpoints = checkpoints_->Statistics();
  return {};
}

std::expected<checkpoint::RunStop, Error> Run::RenderAll(RunFigures& figures) {
  const FilmRelease none;
  for (base::quantity::FrameIndex frame = from_.frame;
       frame.Position() < request_->time_codes.size(); ++frame) {
    auto product_frames = ProductFramesOfFrame(frame);
    if (!product_frames.has_value()) {
      // The frame's error comes first.
      [[maybe_unused]] const auto joined = Joined(figures);
      return std::unexpected(product_frames.error());
    }
    auto ran = RunFrame(frame, *product_frames,
                        writing_ != nullptr ? writing_->release() : none);
    // Every film of the frame before is free once this frame has rendered
    // or stopped. The write of the frame before has ended, or ends now. The
    // run reports that frame then, whether its figures are in or not.
    if (auto joined = JoinedAndReported(figures); !joined.has_value()) {
      return std::unexpected(joined.error());
    }
    if (!ran.has_value()) {
      return std::unexpected(ran.error());
    }
    if (ran->end != FrameEnd::kRendered) {
      return Stopped(*ran, frame, *product_frames);
    }
    pending_ = std::move(ran->pending);
    writing_ = WriteOf(frame, *std::move(product_frames));
  }
  if (auto joined = Joined(figures); !joined.has_value()) {
    return std::unexpected(joined.error());
  }
  return checkpoint::RunStop::kNone;
}

std::expected<std::vector<std::unique_ptr<ProductFrameState>>, Error>
Run::ProductFramesOfFrame(base::quantity::FrameIndex frame) {
  auto product_frames =
      ProductFramesOf(read_->products.at(frame.Position()), frame);
  if (!product_frames.has_value()) {
    return product_frames;
  }
  if (auto resumed = ResumeFrame(frame, *product_frames);
      !resumed.has_value()) {
    return std::unexpected(resumed.error());
  }
  return product_frames;
}

std::expected<void, Error> Run::ResumeFrame(
    base::quantity::FrameIndex frame,
    std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  if (!from_.resumed.has_value() || frame != from_.frame) {
    return {};
  }
  const checkpoint::CheckpointFrame& resumed = *from_.resumed;
  const std::size_t products =
      std::min(product_frames.size(), resumed.products.size());
  for (std::size_t index = 0; index < products; ++index) {
    if (auto taken =
            Resume(*product_frames.at(index), resumed.products.at(index));
        !taken.has_value()) {
      return taken;
    }
  }
  return {};
}

std::expected<checkpoint::RunStop, Error> Run::Suspend(
    base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  if (checkpoints_ == nullptr) {
    UMBRA_LOG_INFO(kCluster,
                   "Suspended, with no checkpoint: the frame in progress "
                   "is lost");
    return checkpoint::RunStop::kSuspend;
  }
  if (auto written = checkpoints_->WriteNow(CheckpointOf(
          request_->time_codes.at(frame.Position()), product_frames));
      !written.has_value()) {
    return std::unexpected(written.error());
  }
  UMBRA_LOG_INFO(kCluster,
                 "Suspended: the checkpoint is {}; running the same "
                 "command again resumes the run",
                 checkpoints_->path());
  return checkpoint::RunStop::kSuspend;
}

Error Run::Abandon(
    base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
    const Error& why) {
  if (checkpoints_ == nullptr) {
    return why;
  }
  if (auto written = checkpoints_->WriteNow(CheckpointOf(
          request_->time_codes.at(frame.Position()), product_frames));
      !written.has_value()) {
    return {why.code(),
            std::format("{}; and its checkpoint could not be written: {}",
                        why.message(), written.error().message())};
  }
  return {why.code(), std::format("{}; the run resumes from its checkpoint, {}",
                                  why.message(), checkpoints_->path())};
}

std::expected<checkpoint::RunStop, Error> Run::Stopped(
    const FrameRan& ran, base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  switch (ran.end) {
    case FrameEnd::kSuspended:
      StopPhases(product_frames, base::diagnostic::PhaseStop::kSuspended);
      return Suspend(frame, product_frames);
    case FrameEnd::kCancelled:
      StopPhases(product_frames, base::diagnostic::PhaseStop::kCancelled);
      UMBRA_LOG_INFO(kCluster,
                     "Cancelled: the frame in progress is not written, "
                     "and the frames written before it stay");
      return checkpoint::RunStop::kCancel;
    case FrameEnd::kAbandoned:
    case FrameEnd::kRendered:
      break;
  }
  return std::unexpected(
      Abandon(frame, product_frames,
              ran.why.value_or(Error(ErrorCode::kInternal,
                                     "the run stopped for no reason"))));
}

Error Run::Unwritten(const Error& why) {
  if (checkpoints_ == nullptr) {
    return why;
  }
  if (auto kept = checkpoints_->WriteNow(writing_->CheckpointOfFailed(
          request_->time_codes.at(written_.Position())));
      !kept.has_value()) {
    return {why.code(),
            std::format("{}; and its checkpoint could not be written: {}",
                        why.message(), kept.error().message())};
  }
  return {why.code(), std::format("{}; the run resumes from its checkpoint, {}",
                                  why.message(), checkpoints_->path())};
}

std::expected<void, Error> Run::JoinedAndReported(RunFigures& figures) {
  if (auto joined = Joined(figures); !joined.has_value()) {
    return joined;
  }
  return SettleReport(Force::kYes);
}

std::expected<void, Error> Run::AwaitLastFigures() {
  const network::protocol::Clock& clock = *pace_.clock;
  const auto until = clock() + network::protocol::kSilence;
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

void Run::KeepFigures(Member& member,
                      const network::transport::Received& received) {
  if (received.kind == MessageKind::kFigures) {
    if (auto figures = network::protocol::ReadFigures(received.payload)) {
      book_.Keep(*std::move(figures), member.figures.number);
    }
  } else if (received.kind == MessageKind::kBye) {
    if (auto left = network::protocol::ReadBye(received.payload);
        left.has_value() && left->figures.has_value()) {
      book_.Keep(*std::move(left->figures), member.figures.number);
    }
    members_->Remove(member);
  }
}

std::expected<void, Error> Run::Settled() {
  if (writing_ != nullptr && writing_->IsDone()) {
    if (const std::optional<Error> failure = writing_->failure()) {
      return std::unexpected(*failure);
    }
  }
  return SettleReport(Force::kNo);
}

std::expected<void, Error> Run::SettleReport(Force force) {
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
  report.peak_rss_bytes = contract::metric::PeakRssBytes();
  report.system = pending.meter.Read();
  AddCheckpoints(checkpoints_.get(), report);
  report.hints = ReportHints(report);
  pending_.reset();
  LogReport(report);
  if (request_->frame_ended) {
    request_->frame_ended(report);
  }
  reports_.push_back(std::move(report));
  return {};
}

bool Run::HasAllFigures(const FrameReport& report) const {
  return std::ranges::all_of(
      report.render_nodes, [&](const RenderNodeFrame& node) {
        return !node.gone.empty() || members_->Find(node.number) == nullptr ||
               book_.Has(report.frame, node.number);
      });
}

void Run::LogRunEnd() const {
  LogClusterMap();
  LogFindings();
}

void Run::LogClusterMap() const {
  if (!reports_.empty()) {
    UMBRA_LOG_INFO(kCluster, "{}", ClusterMapText(ClusterMapOf(reports_)));
  }
}

void Run::LogFindings() const {
  std::vector<contract::metric::Hint> logged;
  for (const FrameReport& report : reports_) {
    std::ranges::copy_if(report.hints, std::back_inserter(logged),
                         [&logged](const contract::metric::Hint& hint) {
                           return !IsLogged(logged, hint);
                         });
  }
  for (const contract::metric::Hint& hint : logged) {
    UMBRA_LOG_INFO(kCluster, "{}", contract::metric::HintLine(hint));
  }
}

bool Run::IsLogged(const std::vector<contract::metric::Hint>& logged,
                   const contract::metric::Hint& hint) {
  return std::ranges::any_of(logged, [&](const contract::metric::Hint& other) {
    return contract::metric::IsSameFinding(hint, other);
  });
}

PendingReport Run::PendingOf(
    base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
    const {
  PendingReport pending{
      .report = {},
      .meter = {},
      .announced = std::chrono::steady_clock::now(),
  };
  pending.report.frame = frame;
  pending.report.time_code = request_->time_codes.at(frame.Position());
  pending.report.run_frames = base::quantity::FrameCount(
      static_cast<std::uint32_t>(request_->time_codes.size()));
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    pending.report.product_file_systems.push_back(
        base::machine::FileSystemOf(product_frame->product.file));
  }
  return pending;
}

std::expected<Run::FrameRan, Error> Run::RunFrame(
    base::quantity::FrameIndex frame,
    std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
    const FilmRelease& previous) {
  PendingReport pending = PendingOf(frame, product_frames);
  BeginProgress(product_frames);
  const network::protocol::FrameAnnouncement announced =
      AnnouncementOf(frame, product_frames);
  members_->SetCurrentFrame(frame);
  Announce(announced);
  FrameRun run(announced, *members_, product_frames,
               {
                   .product_films = &product_films_,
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
  // The render phase starts at the frame's first commit, so that what comes
  // before it, such as a render node's start, counts in the frame's time
  // alone. A frame that no render node committed rendered nothing.
  const std::optional<std::chrono::steady_clock::time_point> committed =
      run.first_committed();
  pending.report.render = committed.has_value()
                              ? std::chrono::steady_clock::now() - *committed
                              : contract::metric::PhaseTime::zero();
  pending.report.render_nodes = run.Result();
  return FrameRan{
      .end = *ended,
      .why = run.abandoned(),
      .pending = std::move(pending),
  };
}

std::unique_ptr<FrameWrite> Run::WriteOf(
    base::quantity::FrameIndex frame,
    std::vector<std::unique_ptr<ProductFrameState>> product_frames) {
  written_ = frame;
  return std::make_unique<FrameWrite>(
      WrittenFrame{
          .frame = frame,
          .time_code = request_->time_codes.at(frame.Position()),
          .time_codes_per_second = read_->time_codes_per_second,
      },
      std::move(product_frames), denoiser_, request_->writing);
}

std::expected<void, Error> Run::Joined(RunFigures& figures) {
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

void Run::BeginProgress(
    std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    product_frame->phase = std::make_unique<base::diagnostic::ProgressPhase>(
        std::format("Rendering {}", product_frame->product.file), "spp",
        product_frame->product.samples_per_pixel.Value(),
        base::diagnostic::ProgressRate::kShown,
        base::diagnostic::ProgressLine::kLater);
    product_frame->progress = ProductProgress(product_frame->phase.get());
    if (product_frame->resumed != nullptr) {
      product_frame->progress.Resumed(product_frame->resumed->ranges.passes());
    }
  }
}

network::protocol::FrameAnnouncement Run::AnnouncementOf(
    base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
    const {
  network::protocol::FrameAnnouncement announced{
      .frame = frame,
      .time_code = request_->time_codes.at(frame.Position()),
      .products = {},
  };
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    announced.products.push_back(product_frame->product.path);
  }
  return announced;
}

void Run::Announce(
    const network::protocol::FrameAnnouncement& announced) const {
  for (Member* const member : members_->accepted()) {
    if (member->IsLive()) {
      member->fit.reset();
      members_->Send(*member, announced);
    }
  }
}

}  // namespace umbra::coordinator::run
