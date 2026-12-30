// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame goes, round by round. src/coordinator/run/frame_run.h says what a
// round is.
//
// 1. Do what is due:
//    a. report the frame before, if it is over. If its write failed, the frame
//       ends with that error;
//    b. begin the progress lines once a render node has committed the frame,
//       or once every product is done, and move the display and the progress
//       line on to the first product frame that is not whole;
//    c. start the product films that the write of the frame before has freed,
//       and answer the films that waited for them.
// 2. End the frame if one of these holds:
//    a. every pass of every product is folded;
//    b. a cancel is confirmed, or the run suspends and no render node is left
//       in it. A run that suspends first loses each render node that has sent
//       no part of its films for kHang (src/coordinator/run/hang_watch.h);
//    c. the render node that a run without a cluster counts on never comes;
//    d. no render node is left, and none can join, since the listener has
//       failed.
// 3. Write the periodic checkpoint if it is due.
// 4. Take the next event from the render nodes, and act on it. If that leaves
//    no render node in a run without a cluster, or in one whose listener has
//    failed, end the frame.
// 5. Fail if no device of any render node has room for the frame.

#include "frame_run.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frame_learning.h"
#include "frame_measures.h"
#include "frame_passes.h"
#include "hang_watch.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/product_view.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::network::transport::MessageKind;

// An error that fails the run for want of a render node: kUnavailable,
// with `message`.
Error Lost(std::string_view message) {
  return {ErrorCode::kUnavailable, std::string(message)};
}

// What the log says of `committed`, the commit of a render node whose join
// gave `devices`: each device's name, with whether it fit the frame and the
// bytes it holds, as "cpu0 fit, 1.2 GB held, gpu0 sat out". A device beyond
// those of the join is named "?".
std::string DevicesLineOf(
    const network::protocol::CommittedFrame& committed,
    const std::vector<network::protocol::NodeDevice>& devices) {
  std::string line;
  for (std::size_t index = 0; index < committed.devices.size(); ++index) {
    const network::protocol::DeviceCommit& device = committed.devices.at(index);
    const std::string_view name = index < devices.size()
                                      ? std::string_view(devices.at(index).name)
                                      : std::string_view("?");
    line += std::format("{}{} {}", line.empty() ? "" : ", ", name,
                        device.fit == network::protocol::DeviceFit::kFits
                            ? std::format("fit, {} held", device.held_bytes)
                            : std::string("sat out"));
  }
  return line;
}

// What filled the memory of the devices of `member` that sat frame `frame`
// out, as an error says it: "; cpu0 of render-01 held 14 GiB: textures 9 GiB,
// …", one part for each such device. When `changes` is empty and the member
// committed the frame, it takes the bytes of the frame's changes from that
// commit. Empty when the member has not committed the frame.
std::string SatOutOf(const Member& member, base::quantity::FrameIndex frame,
                     std::optional<contract::metric::HeldByKind>& changes) {
  const auto commit = std::ranges::find(
      member.figures.commits, frame, &network::protocol::CommittedFrame::frame);
  if (commit == member.figures.commits.end()) {
    return {};
  }
  if (!changes.has_value()) {
    changes = commit->host_copies;
  }
  const std::vector<network::protocol::NodeDevice>& devices =
      member.figures.devices;
  const std::string node = member.figures.host.IsEmpty()
                               ? member.Name()
                               : std::format("{}", member.figures.host);
  std::string text;
  for (std::size_t index = 0; index < commit->devices.size(); ++index) {
    const network::protocol::DeviceCommit& device = commit->devices.at(index);
    if (device.fit == network::protocol::DeviceFit::kSatOut) {
      text += std::format(
          "; {} of {} held {}",
          index < devices.size() ? std::string_view(devices.at(index).name)
                                 : std::string_view("?"),
          node, contract::metric::HeldText(device.held_by_kind, std::nullopt));
    }
  }
  return text;
}

// Whether `commits`, the commits kept of a render node, hold one of frame
// `frame`.
bool HasCommitted(std::span<const network::protocol::CommittedFrame> commits,
                  base::quantity::FrameIndex frame) {
  return std::ranges::any_of(
      commits, [frame](const network::protocol::CommittedFrame& kept) {
        return kept.frame == frame;
      });
}

// Why the coordinator node keeps no commit of frame `frame` of a render node
// while frame `current` renders, as the log says it. `commits` are the commits
// kept of the render node. None when it keeps the commit.
//
// There are two reasons. The run has not announced the frame: it announces
// its frames in order, so those announced are `current` and the ones before
// it. Or the render node has committed the frame. A render node commits a
// frame once, when the frame is announced to it. So the commits kept of a
// render node are at most one for each frame that the run has reached,
// however many kCommitted it sends.
std::optional<std::string_view> WhyDropped(
    std::span<const network::protocol::CommittedFrame> commits,
    base::quantity::FrameIndex frame, base::quantity::FrameIndex current) {
  if (frame > current) {
    return "the run has not announced the frame";
  }
  if (HasCommitted(commits, frame)) {
    return "the render node has committed the frame";
  }
  return std::nullopt;
}

}  // namespace

void FrameBook::Keep(network::protocol::RenderNodeFigures figures,
                     const Member& member) {
  const base::quantity::FrameIndex frame = figures.frame;
  if (!HasAnnounced(frame)) {
    UMBRA_LOG_DEBUG(kCluster,
                    "figures: {}, frame {} dropped: the run has not announced "
                    "the frame",
                    member.Name(), frame);
    return;
  }
  figures_.insert_or_assign({frame, member.figures.number}, std::move(figures));
}

std::expected<FrameEnd, Error> FrameRun::Run() {
  measures_.StartTakingLive();
  while (true) {
    const auto ended = Round();
    if (!ended.has_value()) {
      return std::unexpected(ended.error());
    }
    if (ended->has_value()) {
      return **ended;
    }
  }
}

std::vector<RenderNodeFrame> FrameRun::Result() { return measures_.Result(); }

std::expected<std::optional<FrameEnd>, Error> FrameRun::Round() {
  if (auto begun = BeginRound(); !begun.has_value()) {
    return std::unexpected(begun.error());
  }
  if (IsEveryProductDone()) {
    return FrameEnd::kRendered;
  }
  if (const std::optional<FrameEnd> stopped = Stop(); stopped.has_value()) {
    return stopped;
  }
  AbandonIfTheAwaitedIsGone();
  AbandonIfNoneCanJoin();
  if (abandoned_.has_value()) {
    return FrameEnd::kAbandoned;
  }
  CheckpointIfDue();
  Handle(members_->Next());
  if (abandoned_.has_value()) {
    return FrameEnd::kAbandoned;
  }
  if (auto fits = CheckSomeDeviceFits(); !fits.has_value()) {
    return std::unexpected(fits.error());
  }
  return std::nullopt;
}

std::expected<void, Error> FrameRun::CheckSomeDeviceFits() const {
  if (passes_.IsStopping() || !members_->HasLive() || members_->HasJoining()) {
    return {};
  }
  const auto unfit = [](const Member* member) {
    return !member->IsLive() || member->fit == 0U;
  };
  if (!std::ranges::all_of(members_->accepted(), unfit)) {
    return {};
  }
  std::optional<contract::metric::HeldByKind> changes;
  std::string held;
  for (const Member* const member : members_->accepted()) {
    held += SatOutOf(*member, frame_, changes);
  }
  return std::unexpected(Error(
      ErrorCode::kResourceExhausted,
      std::format(
          "{} fits no device of any render node in the run: every "
          "device sat it out, its memory too small for the frame's "
          "render data{}{}",
          announced_->time_code.has_value()
              ? std::format("frame {}", *announced_->time_code)
              : std::string("the frame at the default time"),
          held,
          changes.has_value()
              ? std::format("; the frame's changes hold {}",
                            contract::metric::HeldText(*changes, std::nullopt))
              : std::string())));
}

bool FrameRun::IsEveryProductDone() const {
  return std::ranges::all_of(*product_frames_, [](const auto& product_frame) {
    return product_frame->IsDone();
  });
}

std::expected<void, Error> FrameRun::BeginRound() {
  if (auto settled = (*settle_)(); !settled.has_value()) {
    return settled;
  }
  const auto learned = learning_->Advance(*members_, (*pace_->clock)());
  if (!learned.has_value()) {
    return std::unexpected(learned.error());
  }
  if (*learned == Released::kYes) {
    passes_.Release();
  }
  if (first_committed_.has_value() || IsEveryProductDone()) {
    passes_.BeginProgress();
  }
  passes_.Advance();
  return passes_.StartFree();
}

std::optional<FrameEnd> FrameRun::Stop() {
  if (control_ != nullptr) {
    confirmation_->Look(*control_, (*pace_->clock)());
  }
  const checkpoint::RunStop asked =
      control_ != nullptr ? control_->requested() : checkpoint::RunStop::kNone;
  if (asked == checkpoint::RunStop::kCancel) {
    learning_->Stop(base::diagnostic::PhaseStop::kCancelled);
    return FrameEnd::kCancelled;
  }
  if (asked != checkpoint::RunStop::kSuspend) {
    return std::nullopt;
  }
  if (suspending_ == Suspending::kNo) {
    StartSuspending();
  }
  LoseTheHung();
  if (members_->HasLive()) {
    return std::nullopt;
  }
  return FrameEnd::kSuspended;
}

void FrameRun::StartSuspending() {
  suspending_ = Suspending::kYes;
  learning_->Stop(base::diagnostic::PhaseStop::kSuspended);
  passes_.DropWaitingRequests();
  UMBRA_LOG_INFO(kCluster,
                 "Suspending: each render node sends its films and leaves");
  for (Member* const member : members_->accepted()) {
    if (member->IsLive()) {
      AskToStop(*member);
    }
  }
}

void FrameRun::AskToStop(Member& member) const {
  Members::SendEmpty(member, MessageKind::kStop);
  member.leaving.Restart((*pace_->clock)());
}

void FrameRun::NoteLeaving(Member& member, MessageKind kind) const {
  if (suspending_ == Suspending::kNo ||
      (kind != MessageKind::kFilmReady && kind != MessageKind::kFilmHeader &&
       kind != MessageKind::kFilmChunk)) {
    return;
  }
  member.leaving.Restart((*pace_->clock)());
}

void FrameRun::LoseTheHung() {
  const auto now = (*pace_->clock)();
  for (Member* const member : members_->accepted()) {
    if (!member->IsLive()) {
      continue;
    }
    if (passes_.IsWaitingForItsTurn(*member)) {
      member->leaving.Restart(now);
      continue;
    }
    const HangWatch::Verdict verdict = member->leaving.Judge(now);
    if (verdict == HangWatch::Verdict::kHung) {
      Lose(*member, std::format("it sent no part of its films for {} s after "
                                "it was asked to leave",
                                kHang.count()));
    } else if (verdict == HangWatch::Verdict::kSlow) {
      UMBRA_LOG_WARNING(
          kCluster,
          "{} was asked to leave, and has sent no part of its films for {}",
          member->Name(),
          base::diagnostic::FormatDuration(member->leaving.Still(now)));
    }
  }
}

void FrameRun::AbandonIfTheAwaitedIsGone() {
  if (cluster_ == Cluster::kYes || abandoned_.has_value() ||
      *awaited_ == nullptr || members_->HasLive() || members_->HasJoining()) {
    return;
  }
  if ((*awaited_)() == Awaited::kGone) {
    abandoned_ = Lost(
        "no render node is left to join the run: the one it started ended "
        "without joining it");
    return;
  }
  // Without a cluster, the render node lost before this frame is the one the
  // run counts on. Its process may still run, hung, but it joins no more.
  if (members_->HasLostIdle()) {
    abandoned_ = Lost(
        "no render node is left to join the run: the one it started was "
        "lost");
  }
}

void FrameRun::AbandonIfNoneCanJoin() {
  if (abandoned_.has_value() || members_->HasLive()) {
    return;
  }
  // The failure is read before the joining render nodes are counted: once the
  // listener has failed, no connection comes after it.
  const std::optional<Error> failure = members_->ListenerFailure();
  if (failure.has_value() && !members_->HasJoining()) {
    abandoned_ = Lost(std::format(
        "no render node is left in the run, and none can join it: the "
        "listener failed: {}",
        failure->message()));
  }
}

void FrameRun::CheckpointIfDue() {
  if (checkpoints_ == nullptr || !previous_->IsAllFree() ||
      !checkpoints_->IsDue()) {
    return;
  }
  checkpoints_->WriteLater(
      CheckpointOf(announced_->time_code, *product_frames_));
}

void FrameRun::Handle(const MemberEvent& event) {
  switch (event.kind) {
    case MemberEvent::Kind::kNone:
      return;
    case MemberEvent::Kind::kJoined:
      measures_.StartTaking(*event.member);
      measures_.Retime();
      if (suspending_ == Suspending::kYes) {
        AskToStop(*event.member);
      } else {
        Announce(*event.member);
      }
      return;
    case MemberEvent::Kind::kLost:
      Lose(*event.member, event.reason);
      return;
    case MemberEvent::Kind::kMessage:
      NoteLeaving(*event.member, event.received.kind);
      if (auto acted = Act(*event.member, event.received); !acted.has_value()) {
        Lose(*event.member, acted.error());
      }
      return;
  }
}

void FrameRun::Lose(Member& member, std::string_view why) {
  UMBRA_LOG_WARNING(kCluster, "Lost {}: {}", member.Name(), why);
  Gone(member, why, Loss::kLost);
}

void FrameRun::Announce(Member& member) const {
  members_->Send(member, *announced_);
  learning_->Announce(member, *members_);
}

std::expected<void, Fault> FrameRun::Act(
    Member& member, const network::transport::Received& received) {
  switch (received.kind) {
    case MessageKind::kCommitted:
      return Committed(member, received.payload);
    case MessageKind::kZoneRequest:
      return passes_.Answer(member, received.payload);
    case MessageKind::kFilmReady:
      return passes_.Authorize(member, received.payload);
    case MessageKind::kFilmHeader:
      return passes_.Begin(member, received.payload);
    case MessageKind::kFilmChunk:
      return passes_.Take(member, received.payload);
    case MessageKind::kPassesLost:
      return passes_.ReturnLost(member, received.payload)
          .transform([&](double passes) { Returned(member, passes); });
    case MessageKind::kBye:
      return Left(member, received.payload);
    case MessageKind::kHeartbeat:
      return passes_.Hear(member, received.payload);
    case MessageKind::kFigures:
      return Figures(member, received.payload);
    case MessageKind::kSamples:
      return learning_->Samples(member, received.payload);
    case MessageKind::kSmallImage:
      return ShowSmallImage(member, received.payload);
    default:
      UMBRA_LOG_DEBUG(kCluster, "a {} message of {} ignored",
                      network::transport::MessageKindName(received.kind),
                      member.Name());
      return {};
  }
}

std::expected<void, Fault> FrameRun::ShowSmallImage(
    const Member& member, std::span<const std::byte> payload) {
  auto image = learning_->SmallImage(member, payload);
  if (!image.has_value() || !image->has_value()) {
    return image.transform(
        [](const std::optional<network::protocol::SmallImageMessage>&) {});
  }
  return passes_.ShowSmallImage((*image)->product, std::move((*image)->pixels));
}

std::expected<void, Fault> FrameRun::Committed(
    Member& member, std::span<const std::byte> payload) {
  auto committed = network::protocol::ReadCommitted(payload);
  if (!committed.has_value()) {
    return std::unexpected(Fault(committed.error().message()));
  }
  UMBRA_LOG_DEBUG(kCluster, "commit: {}, frame {}: {}", member.Name(),
                  committed->frame,
                  DevicesLineOf(*committed, member.figures.devices));
  if (const std::optional<std::string_view> why =
          WhyDropped(member.figures.commits, committed->frame, frame_)) {
    UMBRA_LOG_DEBUG(kCluster, "commit: {}, frame {} dropped: {}", member.Name(),
                    committed->frame, *why);
    return {};
  }
  if (committed->frame == frame_) {
    if (!first_committed_.has_value()) {
      first_committed_ = std::chrono::steady_clock::now();
    }
    member.fit = static_cast<std::uint32_t>(std::ranges::count(
        committed->devices, network::protocol::DeviceFit::kFits,
        &network::protocol::DeviceCommit::fit));
    View(committed->views);
    learning_->Committed(member, *members_);
  }
  member.figures.commits.push_back(*std::move(committed));
  return {};
}

void FrameRun::View(const std::vector<network::protocol::ProductView>& views) {
  if (viewed_ == Viewed::kYes || views.size() != product_frames_->size()) {
    return;
  }
  for (std::size_t index = 0; index < views.size(); ++index) {
    contract::product::RenderProduct& product =
        product_frames_->at(index)->product;
    const network::protocol::ProductView& view = views.at(index);
    product.world_to_camera = view.world_to_camera;
    product.world_to_ndc = view.world_to_ndc;
    product.file_pixel_aspect_ratio = view.file_pixel_aspect_ratio;
  }
  viewed_ = Viewed::kYes;
}

std::expected<void, Fault> FrameRun::Figures(
    const Member& member, std::span<const std::byte> payload) {
  auto figures = network::protocol::ReadFigures(payload);
  if (!figures.has_value()) {
    return std::unexpected(Fault(figures.error().message()));
  }
  UMBRA_LOG_DEBUG(kCluster, "figures: {}, frame {}", member.Name(),
                  figures->frame);
  book_->Keep(*std::move(figures), member);
  return {};
}

std::expected<void, Fault> FrameRun::Left(Member& member,
                                          std::span<const std::byte> payload) {
  auto left = network::protocol::ReadBye(payload);
  if (!left.has_value()) {
    return std::unexpected(Fault(left.error().message()));
  }
  if (left->figures.has_value()) {
    book_->Keep(*std::move(left->figures), member);
  }
  Gone(member, "left: " + LogLeave(member, *left), Loss::kLeft);
  return {};
}

void FrameRun::Returned(const Member& member, double passes) {
  FrameMeasures::Taking& taking = measures_.TakingOf(member);
  taking.returned_passes += passes;
  taking.measures.passes_returned = WholePassesOf(taking.returned_passes);
}

void FrameRun::Gone(Member& member, std::string_view why, Loss loss) {
  if (!member.IsLive()) {
    return;
  }
  member.figures.gone = std::string(why);
  learning_->Gone(member, why);
  FrameMeasures::Taking& taking = measures_.TakingOf(member);
  FrameMeasures::StopTaking(member, taking);
  taking.loss = loss;
  taking.gone = std::string(why);
  members_->Remove(member);
  measures_.Retime();
  Returned(member, passes_.ReturnHeld(member));
  UMBRA_LOG_DEBUG(kCluster, "leave: {}, {}, {} passes returned", member.Name(),
                  why, taking.measures.passes_returned);
  passes_.AnswerWaitingRequests();
  if (members_->HasLive() || suspending_ == Suspending::kYes) {
    return;
  }
  if (cluster_ == Cluster::kNo) {
    abandoned_ = Lost(
        std::format("lost the last render node, {}: {}", member.Name(), why));
    return;
  }
  AbandonIfNoneCanJoin();
  if (!abandoned_.has_value()) {
    UMBRA_LOG_INFO(kCluster, "Waiting for a render node to join");
  }
}

}  // namespace umbra::coordinator::run
