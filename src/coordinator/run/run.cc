// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a run goes through its frames. src/coordinator/run/coordinator_node.cc
// has prepared it, in steps 1 to 4. The steps go on here:
//
// 5. Write the images of the frames that need no pass, from their checkpoints.
// 6. For each frame to render, in order:
//    a. Make the state of each product: its ledger of passes and its progress
//       line. If the frame has a checkpoint, take over its passes and its
//       films.
//    b. Announce the frame to every render node, and run it
//       (src/coordinator/run/frame_run.cc). Meanwhile, the frame before is
//       written. Between two rounds, report the frame before once it is over
//       (SettleReport).
//    c. Wait for the write of the frame before, and report that frame now if it
//       was not. When this frame is whole, that write has freed every product
//       film already, since no film of this frame could fold before.
//    d. If the run was stopped, go to step 8. A suspend first writes the
//       checkpoint and then the images so far. The loss of the last render node
//       writes the checkpoint alone, and a cancel writes nothing.
//    e. Start to write the frame, on a thread of its own, and go on with the
//       next frame. A frame that stays unfinished is saved in its checkpoint
//       first (src/coordinator/run/frame_write.h).
// 7. After the last frame, wait for its write.
// 8. End the run:
//    a. If the run did not fail, tell the render nodes (kEnd). Wait for their
//       figures of the last frame, at most kSilence, and report it.
//    b. Close every connection.
//    c. If the run went through every frame, delete the checkpoints of the
//       finished ones that are left (src/coordinator/run/checkpoints.h).
//    d. If the run did not fail, log the cluster map, and then each hint of the
//       run once.
//
// A write that fails. The round after finds it, and ends the frame that
// renders. Step 6c then writes the checkpoint of the frame that could not be
// written, and the run fails.
//
// The report of a frame is made from three sources: the write gives what it
// measured of the products, FrameRun what it measured of the render nodes, and
// FrameBook what the render nodes sent.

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
#include <string>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "frame_learning.h"
#include "frame_run.h"
#include "frame_write.h"
#include "members.h"
#include "product_frame_state.h"
#include "run_start.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/metric/peak_rss.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/run/cluster_map.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

// The cameras that a frame of `product_frames` learns through in the run of
// `request`, and whether its display shows their small images.
LearningCameras CamerasToLearn(
    const RunRequest& request,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  std::vector<base::quantity::ProductIndex> products =
      CamerasOf(product_frames);
  std::vector<contract::product::PixelWindow> windows;
  windows.reserve(products.size());
  for (const base::quantity::ProductIndex index : products) {
    const contract::product::RenderProduct& product =
        product_frames.at(index.Position())->product;
    windows.push_back(
        contract::pass::LearningImage({
                                          .resolution = product.resolution,
                                          .window = product.window,
                                      })
            .window);
  }
  return {
      .products = std::move(products),
      .windows = std::move(windows),
      .images = request.display != nullptr ? contract::pass::ImageUse::kDisplay
                                           : contract::pass::ImageUse::kNone,
  };
}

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

// Adds to `report` the checkpoints written since the report before, and the
// file system that they are on.
void AddCheckpoints(Checkpoints* UMBRA_NULLABLE checkpoints,
                    FrameReport& report) {
  if (checkpoints == nullptr) {
    return;
  }
  report.checkpoints = checkpoints->TakeWrites();
  report.checkpoint_file_system =
      base::machine::FileSystemOf(checkpoints->directory());
}

// Ends the progress line of each product frame as stopped, for `why`. Otherwise
// the destructor of the phase would end the line as failed, and only after the
// log says that the run stopped.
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
  WarnIfNoneLearns(*request_, read_->guiding);
  RunFigures figures;
  for (const contract::film::ProductFilm& product_film : product_films_) {
    figures.film_bytes.push_back(product_film.reserved_bytes());
  }
  const auto rendered = RenderAndPart(figures);
  if (auto ended = EndCheckpoints(rendered, figures); !ended.has_value()) {
    return std::unexpected(ended.error());
  }
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  figures.stopped = *rendered;
  figures.unfinished = unfinished_;
  LogRunEnd();
  for (const Member* const member : members_->accepted()) {
    figures.render_nodes.push_back(member->figures);
  }
  figures.turned_away = members_->turned_away();
  figures.frames = std::move(reports_);
  return figures;
}

std::expected<checkpoint::RunStop, Error> Run::RenderAndPart(
    RunFigures& figures) {
  auto rendered = RenderAll(figures);
  if (rendered.has_value()) {
    members_->End();
    if (auto last = AwaitLastFigures(); !last.has_value()) {
      rendered = std::unexpected(last.error());
    }
  }
  members_->Close();
  return rendered;
}

std::expected<void, Error> Run::EndCheckpoints(
    const std::expected<checkpoint::RunStop, Error>& rendered,
    RunFigures& figures) {
  if (checkpoints_ == nullptr) {
    return {};
  }
  if (rendered.has_value() && *rendered == checkpoint::RunStop::kNone) {
    if (auto removed = checkpoints_->RemoveFinished(); !removed.has_value()) {
      return removed;
    }
  }
  figures.checkpoints = checkpoints_->Statistics();
  return {};
}

std::expected<checkpoint::RunStop, Error> Run::RenderAll(RunFigures& figures) {
  unfinished_ = base::quantity::FrameCount(
      static_cast<std::uint32_t>(FramesTo(FrameWork::kHeld).size()));
  if (const auto wrote = WriteFromCheckpoints(figures);
      !wrote.has_value() || *wrote != checkpoint::RunStop::kNone) {
    return wrote;
  }
  const std::vector<base::quantity::FrameIndex> frames =
      FramesTo(FrameWork::kRender);
  for (std::size_t index = 0; index < frames.size(); ++index) {
    const auto next = index + 1 < frames.size()
                          ? std::optional(frames.at(index + 1))
                          : std::nullopt;
    if (const auto ran = RenderOne(frames.at(index), next, figures);
        !ran.has_value() || *ran != checkpoint::RunStop::kNone) {
      return ran;
    }
  }
  if (auto joined = Joined(figures); !joined.has_value()) {
    return std::unexpected(joined.error());
  }
  return checkpoint::RunStop::kNone;
}

std::expected<checkpoint::RunStop, Error> Run::RenderOne(
    base::quantity::FrameIndex frame,
    std::optional<base::quantity::FrameIndex> next, RunFigures& figures) {
  auto product_frames = ProductFramesOfFrame(frame);
  if (!product_frames.has_value()) {
    // The frame's error comes first.
    [[maybe_unused]] const auto joined = Joined(figures);
    return std::unexpected(product_frames.error());
  }
  const FilmRelease none;
  auto ran = RunFrame(frame, next, *product_frames,
                      writing_ != nullptr ? writing_->release() : none);
  // When this frame is whole, the write of the frame before has freed every
  // product film, and is over. When this frame stopped early, that write may
  // still run, and is waited for here.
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
  return checkpoint::RunStop::kNone;
}

std::vector<base::quantity::FrameIndex> Run::FramesTo(FrameWork work) const {
  std::vector<base::quantity::FrameIndex> frames;
  for (base::quantity::FrameIndex frame; frame.Position() < from_.frames.size();
       ++frame) {
    if (from_.frames.at(frame.Position()).work == work) {
      frames.push_back(frame);
    }
  }
  return frames;
}

std::expected<checkpoint::RunStop, Error> Run::WriteFromCheckpoints(
    RunFigures& figures) {
  for (const base::quantity::FrameIndex frame : FramesTo(FrameWork::kWrite)) {
    if (const checkpoint::RunStop asked = AskedBetweenFrames();
        asked != checkpoint::RunStop::kNone) {
      return asked;
    }
    if (auto written = WriteFromCheckpoint(frame, figures);
        !written.has_value()) {
      return std::unexpected(written.error());
    }
  }
  return checkpoint::RunStop::kNone;
}

std::expected<void, Error> Run::WriteFromCheckpoint(
    base::quantity::FrameIndex frame, RunFigures& figures) {
  auto product_frames = ProductFramesOfFrame(frame);
  if (!product_frames.has_value()) {
    return std::unexpected(product_frames.error());
  }
  PendingReport pending = PendingOf(frame, *product_frames);
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames) {
    if (auto started = StartFilm(*product_frame, product_films_);
        !started.has_value()) {
      return started;
    }
  }
  writing_ = WriteOf(frame, *std::move(product_frames));
  // Only a finished frame has a report: this run rendered nothing of the other.
  if (left_ == Unfinished::kNo) {
    pending_ = std::move(pending);
  }
  while (!writing_->IsDone()) {
    if (auto heard = HearBetweenFrames(); !heard.has_value()) {
      return heard;
    }
  }
  return JoinedAndReported(figures);
}

checkpoint::RunStop Run::AskedBetweenFrames() {
  if (request_->control == nullptr) {
    return checkpoint::RunStop::kNone;
  }
  confirmation_->Look(*request_->control, (*pace_.clock)());
  const checkpoint::RunStop asked = request_->control->requested();
  if (asked == checkpoint::RunStop::kSuspend) {
    UMBRA_LOG_INFO(kCluster,
                   "Suspended: running the same command again resumes the run");
  } else if (asked == checkpoint::RunStop::kCancel) {
    UMBRA_LOG_INFO(kCluster, "Cancelled: the files written before stay");
  }
  return asked;
}

std::expected<void, Error> Run::HearBetweenFrames() {
  const auto event = members_->Next();
  if (!event.has_value()) {
    return std::unexpected(event.error());
  }
  if (event->kind == MemberEvent::Kind::kLost) {
    members_->Lose(*event->member, event->reason);
  } else if (event->kind == MemberEvent::Kind::kMessage) {
    KeepFigures(*event->member, event->received);
  }
  return {};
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
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames) {
    HandOut(*product_frame, request_->to_pass);
  }
  return product_frames;
}

std::expected<void, Error> Run::ResumeFrame(
    base::quantity::FrameIndex frame,
    std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  const std::string& file = from_.frames.at(frame.Position()).checkpoint;
  if (file.empty()) {
    return {};
  }
  auto read = checkpoint::ReadCheckpoint(file);
  if (!read.has_value()) {
    return std::unexpected(NotResumable(read.error().message()));
  }
  const auto stored =
      std::make_shared<const checkpoint::StoredCheckpoint>(*std::move(read));
  const std::vector<checkpoint::CheckpointProduct>& resumed =
      stored->frame.products;
  const std::size_t products = std::min(product_frames.size(), resumed.size());
  for (std::size_t index = 0; index < products; ++index) {
    // The pointer to one product keeps the whole checkpoint alive.
    if (auto taken =
            Resume(*product_frames.at(index),
                   std::shared_ptr<const checkpoint::CheckpointProduct>(
                       stored, &resumed.at(index)));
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
  const std::optional<base::quantity::TimeCode> time_code =
      request_->time_codes.at(frame.Position());
  if (auto written =
          checkpoints_->WriteNow(CheckpointOf(time_code, product_frames));
      !written.has_value()) {
    return std::unexpected(written.error());
  }
  WriteSoFar(frame, product_frames);
  UMBRA_LOG_INFO(kCluster,
                 "Suspended: the checkpoint is {}; running the same "
                 "command again resumes the run",
                 checkpoints_->PathOf(time_code));
  return checkpoint::RunStop::kSuspend;
}

void Run::WriteSoFar(
    base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  const WrittenFrame written{
      .frame = frame,
      .time_code = request_->time_codes.at(frame.Position()),
      .time_codes_per_second = read_->time_codes_per_second,
  };
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    std::expected<void, Error> started;
    if (product_frame->product_film == nullptr &&
        product_frame->resumed != nullptr) {
      started = StartFilm(*product_frame, product_films_);
    }
    if (product_frame->product_film == nullptr ||
        (started.has_value() &&
         product_frame->product_film->folded().passes() ==
             base::quantity::PassCount())) {
      continue;
    }
    const auto image = started.and_then(
        [&] { return WriteImage(*product_frame, written, denoiser_); });
    if (!image.has_value()) {
      UMBRA_LOG_WARNING(kCluster, "the image so far is not written: {}",
                        image.error().message());
    }
  }
}

Error Run::Abandon(
    base::quantity::FrameIndex frame,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
    const Error& why) {
  if (checkpoints_ == nullptr) {
    return why;
  }
  const std::optional<base::quantity::TimeCode> time_code =
      request_->time_codes.at(frame.Position());
  if (auto written =
          checkpoints_->WriteNow(CheckpointOf(time_code, product_frames));
      !written.has_value()) {
    return {why.code(),
            std::format("{}; and its checkpoint could not be written: {}",
                        why.message(), written.error().message())};
  }
  return {why.code(),
          std::format("{}; the run resumes from its checkpoint, {}",
                      why.message(), checkpoints_->PathOf(time_code))};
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
                     "and every file that was there before stays");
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
  const std::optional<base::quantity::TimeCode> time_code =
      request_->time_codes.at(written_.Position());
  if (writing_->kept() == Kept::kNo) {
    if (auto kept =
            checkpoints_->WriteNow(writing_->CheckpointOfFailed(time_code));
        !kept.has_value()) {
      return {why.code(),
              std::format("{}; and its checkpoint could not be written: {}",
                          why.message(), kept.error().message())};
    }
  }
  return {why.code(),
          std::format("{}; the run resumes from its checkpoint, {}",
                      why.message(), checkpoints_->PathOf(time_code))};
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
    if (!HearBetweenFrames().has_value()) {
      break;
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
    auto left = network::protocol::ReadBye(received.payload);
    if (left.has_value()) {
      LogLeave(member, *left);
    }
    if (left.has_value() && left->figures.has_value()) {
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
  if (left_ == Unfinished::kNo) {
    ReportFinished(report);
  }
  reports_.push_back(std::move(report));
  return {};
}

void Run::ReportFinished(const FrameReport& report) {
  if (request_->frame_ended) {
    request_->frame_ended(report);
  }
  // Only now: a run killed before the report writes it when it goes on from the
  // checkpoint.
  if (checkpoints_ != nullptr) {
    checkpoints_->Finished(report.time_code);
  }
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
  pending.report.idle_gpus = request_->idle_gpus;
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    pending.report.product_file_systems.push_back(
        base::machine::FileSystemOf(product_frame->product.file));
  }
  return pending;
}

std::expected<Run::FrameRan, Error> Run::RunFrame(
    base::quantity::FrameIndex frame,
    std::optional<base::quantity::FrameIndex> next,
    std::vector<std::unique_ptr<ProductFrameState>>& product_frames,
    const FilmRelease& previous) {
  PendingReport pending = PendingOf(frame, product_frames);
  network::protocol::FrameAnnouncement announced =
      AnnouncementOf(frame, next, product_frames);
  const GuidingOutcome guiding =
      GuidingOf(*request_, read_->guiding.at(frame.Position()));
  announced.guiding = guiding == GuidingOutcome::kGuided
                          ? network::protocol::FrameGuiding::kGuided
                          : network::protocol::FrameGuiding::kUnguided;
  FrameLearning learning(frame, announced.time_code, guiding,
                         CamerasToLearn(*request_, product_frames),
                         request_->awaited);
  members_->SetCurrentFrame(frame);
  Announce(announced);
  FrameRun run(announced, *members_, product_frames,
               SharesOf(previous, learning), request_->display);
  const auto ended = run.Run();
  if (!ended.has_value()) {
    return std::unexpected(ended.error());
  }
  // The render phase starts at the frame's first commit, or once the
  // learning phase has sent the field, so that what comes before it, such as
  // a render node's start, counts in the frame's time alone. A frame that no
  // render node committed rendered nothing.
  const std::optional<std::chrono::steady_clock::time_point> committed =
      run.first_committed();
  pending.report.render =
      committed.has_value()
          ? std::chrono::steady_clock::now() -
                std::max(*committed, learning.ended().value_or(*committed))
          : contract::metric::PhaseTime::zero();
  pending.report.guiding = learning.report();
  pending.report.render_nodes = run.Result();
  return FrameRan{
      .end = *ended,
      .why = run.abandoned(),
      .pending = std::move(pending),
  };
}

FrameShares Run::SharesOf(const FilmRelease& previous,
                          FrameLearning& learning) {
  return {
      .product_films = &product_films_,
      .previous = &previous,
      .pace = &pace_,
      .cluster = request_->cluster,
      .awaited = &request_->awaited,
      .control = request_->control,
      .confirmation = confirmation_,
      .checkpoints = checkpoints_.get(),
      .book = &book_,
      .settle = &settle_,
      .learning = &learning,
  };
}

std::unique_ptr<FrameWrite> Run::WriteOf(
    base::quantity::FrameIndex frame,
    std::vector<std::unique_ptr<ProductFrameState>> product_frames) {
  written_ = frame;
  left_ = std::ranges::all_of(
              product_frames,
              [](const auto& product_frame) { return product_frame->IsLast(); })
              ? Unfinished::kNo
              : Unfinished::kYes;
  if (left_ == Unfinished::kYes) {
    unfinished_ += base::quantity::FrameCount(1);
  }
  // The checkpoint of a frame written from it is on the disk already.
  const Kept kept = from_.frames.at(frame.Position()).work == FrameWork::kWrite
                        ? Kept::kYes
                        : Kept::kNo;
  return std::make_unique<FrameWrite>(
      WrittenFrame{
          .frame = frame,
          .time_code = request_->time_codes.at(frame.Position()),
          .time_codes_per_second = read_->time_codes_per_second,
          .kept = kept,
          .save_in = left_ == Unfinished::kYes && kept == Kept::kNo
                         ? checkpoints_.get()
                         : nullptr,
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

network::protocol::FrameAnnouncement Run::AnnouncementOf(
    base::quantity::FrameIndex frame,
    std::optional<base::quantity::FrameIndex> next,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames)
    const {
  network::protocol::FrameAnnouncement announced{
      .frame = frame,
      .time_code = request_->time_codes.at(frame.Position()),
      .products = {},
      .next = next,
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
