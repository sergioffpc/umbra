// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame of a run is handed out and folded: see frame_run.h.
//
// 1. Each round first does what the run does between two rounds (Settle),
//    moves the display and the progress lines on to the oldest product
//    frame not yet whole, and starts the films of each product that the
//    frame before's write has freed, answering the films that waited for
//    them.
// 2. It ends the frame once every product holds every pass, as the run is
//    asked to stop, or once the render node the run counts on is gone;
//    writes the periodic checkpoint when it is due, once the frame before
//    is written whole; then acts on the next event among the render nodes.
// 3. A film folded whole measures its render node's rate on the product,
//    from the time since its last film, or its first block, and its cost,
//    from its grant to now; T is chosen again for every render node as a
//    cost changes, and as one joins or leaves.
// 4. A frame that every render node in the run has committed with no
//    device that fits fails the run, naming it.
// 5. What the coordinator measures of each render node over the frame,
//    from the bytes its connection received to the passes it returned, is
//    taken from the frame's start, or its join, until it goes, or the
//    frame ends.

#include "frame_run.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "film_display.h"
#include "frame_measures.h"
#include "frame_passes.h"
#include "members.h"
#include "product_film.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/film_fold.h"
#include "umbra/coordinator/film_interval.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/render_product.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// A failure of the run with the render node: kUnavailable with `message`.
Error Lost(std::string_view message) {
  return {ErrorCode::kUnavailable, std::string(message)};
}

}  // namespace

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

std::vector<RenderNodeFrame> FrameMeasures::Result() {
  std::vector<RenderNodeFrame> nodes;
  for (const Member* const member : members_->accepted()) {
    const auto taking = taking_.find(member->figures.number);
    if (taking == taking_.end()) {
      continue;
    }
    if (taking->second.open == Open::kYes) {
      StopTaking(*member, taking->second);
    }
    RenderNodeFrame& node = nodes.emplace_back();
    node.number = member->figures.number;
    node.host = member->figures.host;
    node.devices = member->figures.devices;
    node.fit = FitOf(*member);
    node.measures = taking->second.measures;
    node.lost =
        taking->second.loss == Loss::kLost && !taking->second.gone.empty()
            ? RenderNodeFrame::Lost::kYes
            : RenderNodeFrame::Lost::kNo;
    node.gone = taking->second.gone;
  }
  return nodes;
}

void FrameMeasures::StartTakingLive() {
  for (const Member* const member : members_->accepted()) {
    if (member->IsLive()) {
      StartTaking(*member);
    }
  }
}

std::expected<std::optional<FrameEnd>, Error> FrameRun::Round() {
  if (auto begun = BeginRound(); !begun.has_value()) {
    return std::unexpected(begun.error());
  }
  if (std::ranges::all_of(*films_,
                          [](const auto& film) { return film->IsDone(); })) {
    return FrameEnd::kRendered;
  }
  if (const std::optional<FrameEnd> stopped = Stop(); stopped.has_value()) {
    return stopped;
  }
  AbandonIfTheAwaitedIsGone();
  if (abandoned_.has_value()) {
    return FrameEnd::kAbandoned;
  }
  CheckpointIfDue();
  if (auto heard = Listen(); !heard.has_value()) {
    return std::unexpected(heard.error());
  }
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
  return std::unexpected(Error(
      ErrorCode::kResourceExhausted,
      std::format("{} fits no device of any render node in the run: every "
                  "device sat it out, its memory too small for the frame's "
                  "render data",
                  announced_->time_code.has_value()
                      ? std::format("frame {}", *announced_->time_code)
                      : std::string("the frame at the default time"))));
}

std::expected<void, Error> FrameRun::BeginRound() {
  if (auto settled = (*settle_)(); !settled.has_value()) {
    return settled;
  }
  passes_.Advance();
  return passes_.StartFree();
}

std::expected<void, Error> FrameRun::Listen() {
  const auto event = members_->Next();
  if (!event.has_value()) {
    return std::unexpected(event.error());
  }
  Handle(*event);
  return {};
}

std::optional<FrameEnd> FrameRun::Stop() {
  if (control_ != nullptr) {
    confirmation_->Look(*control_, (*pace_->clock)());
  }
  const render::RunStop asked =
      control_ != nullptr ? control_->requested() : render::RunStop::kNone;
  if (asked == render::RunStop::kCancel) {
    return FrameEnd::kCancelled;
  }
  if (asked != render::RunStop::kSuspend) {
    return std::nullopt;
  }
  if (suspending_ == Suspending::kNo) {
    StartSuspending();
  }
  if (members_->HasLive()) {
    return std::nullopt;
  }
  return FrameEnd::kSuspended;
}

void FrameRun::StartSuspending() {
  suspending_ = Suspending::kYes;
  passes_.DropWaitingRequests();
  UMBRA_LOG_INFO(kCluster,
                 "Suspending: each render node sends its films and leaves");
  for (Member* const member : members_->accepted()) {
    if (member->IsLive()) {
      members_->SendEmpty(*member, MessageKind::kStop);
    }
  }
}

void FrameRun::AbandonIfTheAwaitedIsGone() {
  if (cluster_ == Cluster::kYes || abandoned_.has_value() ||
      *awaited_ == nullptr || members_->HasLive() || members_->HasJoining() ||
      (*awaited_)() == Awaited::kMayJoin) {
    return;
  }
  abandoned_ = Lost(
      "no render node is left to join the run: the one it started ended "
      "without joining it");
}

bool FramePasses::IsStopping() const {
  return control_ != nullptr && control_->requested() != render::RunStop::kNone;
}

void FrameRun::CheckpointIfDue() {
  if (checkpoints_ == nullptr || !previous_->IsAllFree() ||
      !checkpoints_->IsDue()) {
    return;
  }
  checkpoints_->WriteLater(CheckpointOf(announced_->time_code, *films_));
}

void FrameMeasures::StartTaking(const Member& member) {
  const cluster::Connection& connection = *member.link.control;
  taking_.try_emplace(member.figures.number,
                      Taking{
                          .received = connection.figures().received_bytes,
                          .link = connection.link(),
                          .measures = {},
                          .rated_passes = 0,
                          .rated_seconds = 0.0,
                          .interval_seconds = 0.0,
                          .blocks = 0,
                          .film_seconds = 0.0,
                          .fold_seconds = 0.0,
                          .films_timed = 0,
                          .open = Open::kYes,
                          .loss = Loss::kLost,
                          .gone = {},
                      });
}

void FrameMeasures::StopTaking(const Member& member, Taking& taking) {
  const cluster::Connection& connection = *member.link.control;
  NodeMeasures& measures = taking.measures;
  measures.received_bytes =
      connection.figures().received_bytes - taking.received;
  if (const auto link = connection.link(); link.has_value()) {
    const cluster::LinkFigures before = taking.link.value_or(*link);
    measures.segments_sent = link->segments_sent - before.segments_sent;
    measures.segments_retransmitted =
        link->segments_retransmitted - before.segments_retransmitted;
    measures.receive_buffer_ceiling = link->receive_buffer_ceiling;
  }
  if (taking.rated_seconds > 0.0) {
    measures.rate =
        static_cast<double>(taking.rated_passes) / taking.rated_seconds;
  }
  if (taking.blocks > 0) {
    measures.film_interval_seconds =
        taking.interval_seconds / static_cast<double>(taking.blocks);
  }
  if (taking.films_timed > 0) {
    const auto films = static_cast<double>(taking.films_timed);
    measures.film_seconds = taking.film_seconds / films;
    measures.film_fold_seconds = taking.fold_seconds / films;
  }
  taking.open = Open::kNo;
}

std::optional<std::uint32_t> FrameMeasures::FitOf(const Member& member) const {
  for (const remote::CommittedFrame& committed : member.figures.commits) {
    if (committed.frame == frame_) {
      return static_cast<std::uint32_t>(
          std::ranges::count(committed.devices, remote::DeviceFit::kFits,
                             &remote::DeviceCommit::fit));
    }
  }
  return std::nullopt;
}

FrameMeasures::Taking& FrameMeasures::TakingOf(const Member& member) {
  StartTaking(member);
  return taking_.at(member.figures.number);
}

void FrameRun::Handle(const MemberEvent& event) {
  switch (event.kind) {
    case MemberEvent::Kind::kNone:
      return;
    case MemberEvent::Kind::kJoined:
      measures_.StartTaking(*event.member);
      measures_.Retime();
      if (suspending_ == Suspending::kYes) {
        members_->SendEmpty(*event.member, MessageKind::kStop);
      } else {
        Announce(*event.member);
      }
      return;
    case MemberEvent::Kind::kLost:
      Lose(*event.member, event.reason);
      return;
    case MemberEvent::Kind::kMessage:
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
}

std::expected<void, Error> FramePasses::StartFree() {
  for (std::size_t index = 0; index < films_->size(); ++index) {
    ProductFilm& film = *films_->at(index);
    if (film.fold != nullptr || !previous_->IsFree(index)) {
      continue;
    }
    if (index >= folds_->size()) {
      return std::unexpected(
          Error(ErrorCode::kInternal,
                std::format("{} products, films reserved for {}",
                            films_->size(), folds_->size())));
    }
    film.fold = &folds_->at(index);
    if (auto started = film.fold->Start(film.layout); !started.has_value()) {
      return std::unexpected(Error(
          ErrorCode::kInternal,
          std::format("{}: {}", film.product.file, started.error().message())));
    }
    if (auto resumed = Resumed(film); !resumed.has_value()) {
      return resumed;
    }
  }
  AnswerWaiting();
  return {};
}

std::expected<void, Error> FramePasses::Resumed(ProductFilm& film) {
  if (film.resumed == nullptr) {
    return {};
  }
  if (auto resumed =
          film.fold->Resume(film.resumed->ranges, ResumedFilmOf(film));
      !resumed.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInternal,
        std::format("{}: {}", film.product.file, resumed.error().message())));
  }
  if (film.figures.product == shown_ && shown_film_.has_value()) {
    shown_film_.value().Show(film.fold->film());
  }
  if (film.IsDone() && film.ended == ProductFilm::Told::kNo) {
    End(film);
  }
  return {};
}

void FramePasses::AnswerWaiting() {
  const std::vector<WaitingFilm> waiting = std::exchange(waiting_, {});
  for (const WaitingFilm& film : waiting) {
    Member* const sender = members_->Find(film.sender);
    if (sender == nullptr) {
      continue;
    }
    if (films_->at(film.product.product)->fold == nullptr) {
      waiting_.push_back(film);
      continue;
    }
    Ready(*sender, film.product);
  }
}

std::expected<void, Fault> FrameRun::Act(Member& member,
                                         const cluster::Received& received) {
  switch (received.kind) {
    case MessageKind::kCommitted:
      return Committed(member, received.payload);
    case MessageKind::kBlockRequest:
      return passes_.Answer(member, received.payload);
    case MessageKind::kFilmReady:
      return passes_.Authorize(member, received.payload);
    case MessageKind::kFilmHeader:
      return passes_.Begin(member, received.payload);
    case MessageKind::kFilmChunk:
      return passes_.Take(member, received.payload);
    case MessageKind::kLeave:
      return Left(member, received.payload);
    case MessageKind::kHeartbeat:
      return passes_.Hear(member, received.payload);
    case MessageKind::kFigures:
      return Figures(member, received.payload);
    default:
      UMBRA_LOG_DEBUG(kCluster, "a {} message of {} ignored",
                      cluster::MessageKindName(received.kind), member.Name());
      return {};
  }
}

std::expected<void, Fault> FrameRun::Committed(
    Member& member, std::span<const std::byte> payload) {
  auto committed = remote::ReadCommitted(payload);
  if (!committed.has_value()) {
    return std::unexpected(Fault(committed.error().message()));
  }
  const std::vector<remote::NodeDevice>& devices = member.figures.devices;
  std::string line;
  for (std::size_t index = 0; index < committed->devices.size(); ++index) {
    const remote::DeviceCommit& device = committed->devices.at(index);
    const std::string_view name = index < devices.size()
                                      ? std::string_view(devices.at(index).name)
                                      : std::string_view("?");
    line += std::format(
        "{}{} {}", line.empty() ? "" : ", ", name,
        device.fit == remote::DeviceFit::kFits
            ? std::format("fit, {} held", core::FormatBytes(device.held_bytes))
            : std::string("sat out"));
  }
  UMBRA_LOG_DEBUG(kCluster, "commit: {}, frame {}: {}", member.Name(),
                  committed->frame, line);
  if (committed->frame == frame_) {
    member.fit = static_cast<std::uint32_t>(
        std::ranges::count(committed->devices, remote::DeviceFit::kFits,
                           &remote::DeviceCommit::fit));
    View(committed->views);
  }
  member.figures.commits.push_back(*std::move(committed));
  return {};
}

void FrameRun::View(const std::vector<remote::ProductView>& views) {
  if (viewed_ == Viewed::kYes || views.size() != films_->size()) {
    return;
  }
  for (std::size_t index = 0; index < views.size(); ++index) {
    render::RenderProduct& product = films_->at(index)->product;
    const remote::ProductView& view = views.at(index);
    product.world_to_camera = view.world_to_camera;
    product.world_to_ndc = view.world_to_ndc;
    product.file_pixel_aspect_ratio = view.file_pixel_aspect_ratio;
  }
  viewed_ = Viewed::kYes;
}

std::expected<void, Fault> FrameRun::Figures(
    const Member& member, std::span<const std::byte> payload) {
  auto figures = remote::ReadFigures(payload);
  if (!figures.has_value()) {
    return std::unexpected(Fault(figures.error().message()));
  }
  UMBRA_LOG_DEBUG(kCluster, "figures: {}, frame {}", member.Name(),
                  figures->frame);
  book_->Keep(member.figures.number, *std::move(figures));
  return {};
}

std::expected<void, Fault> FrameRun::Left(Member& member,
                                          std::span<const std::byte> payload) {
  auto left = remote::ReadLeave(payload);
  if (!left.has_value()) {
    return std::unexpected(Fault(left.error().message()));
  }
  if (left->figures.has_value()) {
    book_->Keep(member.figures.number, *std::move(left->figures));
  }
  std::string why = left->reason;
  if (!left->message.empty()) {
    why += ": " + left->message;
    UMBRA_LOG_WARNING(kCluster, "{} left the run: {}", member.Name(), why);
  } else {
    UMBRA_LOG_INFO(kCluster, "{} left the run: {}", member.Name(), why);
  }
  Gone(member, "left: " + why, Loss::kLeft);
  return {};
}

void FrameRun::Gone(Member& member, std::string_view why, Loss loss) {
  if (!member.IsLive()) {
    return;
  }
  member.figures.gone = std::string(why);
  FrameMeasures::Taking& taking = measures_.TakingOf(member);
  FrameMeasures::StopTaking(member, taking);
  taking.loss = loss;
  taking.gone = std::string(why);
  members_->Remove(member);
  measures_.Retime();
  taking.measures.passes_returned += passes_.ReturnHeld(member);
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
  UMBRA_LOG_INFO(kCluster, "Waiting for a render node to join");
}

std::uint64_t FramePasses::ReturnHeld(const Member& member) {
  const std::uint32_t number = member.figures.number;
  std::uint64_t passes = 0;
  for (const std::unique_ptr<ProductFilm>& film : *films_) {
    const device::PassRanges returned = film->ledger->Return(number);
    passes += returned.passes();
    if (returned.passes() > 0) {
      UMBRA_LOG_DEBUG(kCluster, "returned: {}, {} passes of {}", member.Name(),
                      returned.passes(), film->product.file);
    }
    film->progress.Lost(number);
    if (film->fold != nullptr) {
      static_cast<void>(film->fold->Drop(number));
      GrantNext(*film);
    }
  }
  std::erase_if(waiting_, [number](const WaitingFilm& film) {
    return film.sender == number;
  });
  std::erase(waiting_requests_, number);
  return passes;
}

std::expected<void, Fault> FramePasses::Answer(
    Member& member, std::span<const std::byte> payload) {
  const auto request = remote::ReadPassRequest(payload);
  if (!request.has_value()) {
    return std::unexpected(Fault(request.error().message()));
  }
  if (request->frame == frame_) {
    Serve(member);
  }
  return {};
}

void FramePasses::Serve(Member& member) {
  if (IsStopping()) {
    return;
  }
  TellEnded(member);
  if (HandBlock(member) != nullptr) {
    return;
  }
  const std::uint32_t number = member.figures.number;
  UMBRA_LOG_DEBUG(kCluster,
                  "assign: {}, frame {}, no pass left; the request waits",
                  member.Name(), frame_);
  if (std::ranges::find(waiting_requests_, number) == waiting_requests_.end()) {
    waiting_requests_.push_back(number);
  }
}

void FramePasses::TellEnded(Member& member) {
  for (const std::unique_ptr<ProductFilm>& film : *films_) {
    if (film->ended == ProductFilm::Told::kYes &&
        told_ended_.emplace(member.figures.number, film->figures.product)
            .second) {
      SendEnd(member, *film);
    }
  }
}

ProductFilm* UMBRA_NULLABLE FramePasses::HandBlock(Member& member) {
  for (const std::unique_ptr<ProductFilm>& film : *films_) {
    if (film->ended == ProductFilm::Told::kYes) {
      continue;
    }
    const device::PassBatch passes =
        film->ledger->Take(member.figures.number, BlockSize(member, *film));
    if (!passes.IsEmpty()) {
      Hand(member, *film, passes);
      return film.get();
    }
  }
  return nullptr;
}

void FramePasses::SendEnd(Member& member, const ProductFilm& film) {
  members_->Send(member, remote::PassBlock{
                             .product =
                                 {
                                     .frame = frame_,
                                     .product = film.figures.product,
                                 },
                             .passes = {.first = 0, .end = 0},
                             .film_interval = member.film_interval.interval,
                         });
}

void FramePasses::AnswerWaitingRequests() {
  const std::vector<std::uint32_t> waiting =
      std::exchange(waiting_requests_, {});
  for (const std::uint32_t number : waiting) {
    if (Member* const member = members_->Find(number); member != nullptr) {
      Serve(*member);
    }
  }
}

std::uint32_t FramePasses::BlockSize(const Member& member,
                                     const ProductFilm& film) const {
  const auto rate =
      pace_->rates.find({member.figures.number, film.figures.product});
  if (rate == pace_->rates.end()) {
    return std::max<std::uint32_t>(
        member.fit.value_or(
            static_cast<std::uint32_t>(member.figures.devices.size())),
        1);
  }
  const double passes =
      std::floor(rate->second * member.film_interval.interval.count());
  constexpr auto kMost =
      static_cast<double>(std::numeric_limits<std::uint32_t>::max());
  return static_cast<std::uint32_t>(std::clamp(passes, 1.0, kMost));
}

void FramePasses::Hand(Member& member, ProductFilm& film,
                       device::PassBatch passes) {
  const std::uint32_t number = member.figures.number;
  const auto now = (*pace_->clock)();
  film.since.try_emplace(number, now);
  const auto rate = pace_->rates.find({number, film.figures.product});
  const FilmInterval& interval = member.film_interval;
  UMBRA_LOG_DEBUG(
      kCluster,
      "assign: {}, frame {}, product {}, passes {} to {}, {}, T {:.3g} s; "
      "{} left",
      member.Name(), frame_, film.figures.product, passes.first, passes.end,
      rate == pace_->rates.end()
          ? std::string("no rate yet")
          : std::format("at {:.3g} passes/s", rate->second),
      interval.interval.count(), film.ledger->PassesLeft());
  FrameMeasures::CountInterval(measures_->TakingOf(member), interval);
  members_->Send(member, remote::PassBlock{
                             .product =
                                 {
                                     .frame = frame_,
                                     .product = film.figures.product,
                                 },
                             .passes = passes,
                             .film_interval = interval.interval,
                         });
}

void FrameMeasures::CountInterval(Taking& taking,
                                  const FilmInterval& interval) {
  taking.interval_seconds += interval.interval.count();
  ++taking.blocks;
  NoteHeld(taking, interval);
}

void FrameMeasures::NoteHeld(Taking& taking, const FilmInterval& interval) {
  std::optional<FilmInterval>& held = taking.measures.film_interval_held;
  if (interval.IsHeld() &&
      (!held.has_value() || interval.wanted > held->wanted)) {
    held = interval;
  }
}

void FramePasses::End(ProductFilm& film) {
  film.ended = ProductFilm::Told::kYes;
  for (Member* const member : members_->accepted()) {
    if (!member->IsLive()) {
      continue;
    }
    SendEnd(*member, film);
    if (measures_->FitOf(*member).has_value()) {
      told_ended_.emplace(member->figures.number, film.figures.product);
    }
  }
  AnswerWaitingRequests();
}

std::expected<ProductFilm*, Fault> FramePasses::FilmOf(
    remote::ProductFrame product) const {
  if (product.frame != frame_ || product.product >= films_->size()) {
    return std::unexpected(
        std::format("a film of frame {}, product {}, not rendering",
                    product.frame, product.product));
  }
  return films_->at(product.product).get();
}

std::expected<void, Fault> FramePasses::Authorize(
    Member& member, std::span<const std::byte> payload) {
  const auto ready = remote::ReadFilmReady(payload);
  if (!ready.has_value()) {
    return std::unexpected(Fault(ready.error().message()));
  }
  const auto film = FilmOf(ready->product);
  if (!film.has_value()) {
    return std::unexpected(film.error());
  }
  if ((*film)->fold == nullptr) {
    UMBRA_LOG_DEBUG(kCluster,
                    "film: {}, frame {}, product {} waits for the frame "
                    "before's write",
                    member.Name(), ready->product.frame,
                    ready->product.product);
    waiting_.push_back(
        {.sender = member.figures.number, .product = ready->product});
    return {};
  }
  Ready(member, ready->product);
  return {};
}

void FramePasses::Ready(Member& member, remote::ProductFrame product) {
  FilmFold& fold = *films_->at(product.product)->fold;
  if (fold.Ready(member.figures.number) == FilmFold::Answer::kWait) {
    return;
  }
  Grant(member, product);
}

void FramePasses::Grant(Member& member, remote::ProductFrame product) {
  ProductFilm& film = *films_->at(product.product);
  film.granted = (*pace_->clock)();
  film.folding = {};
  members_->Send(member, remote::FilmGrant{.product = product});
}

void FramePasses::GrantNext(const ProductFilm& film) {
  const std::optional<std::uint32_t> next = film.fold->GrantNext();
  if (!next.has_value()) {
    return;
  }
  if (Member* const sender = members_->Find(*next); sender != nullptr) {
    Grant(*sender, {.frame = frame_, .product = film.figures.product});
  }
}

std::expected<void, Fault> FramePasses::Begin(
    const Member& member, std::span<const std::byte> payload) {
  auto head = remote::ReadFilmHead(payload);
  if (!head.has_value()) {
    return std::unexpected(Fault(head.error().message()));
  }
  const auto film = FilmOf(head->product);
  if (!film.has_value()) {
    return std::unexpected(film.error());
  }
  ProductFilm& into = **film;
  if (into.fold == nullptr) {
    return std::unexpected(
        std::format("a film of {} that was not let go", into.product.file));
  }
  const bool beyond =
      !head->ranges.ranges().empty() &&
      head->ranges.ranges().back().end > into.product.samples_per_pixel;
  auto begun = beyond ? std::expected<void, Error>(std::unexpected(
                            Error(ErrorCode::kInvalidArgument,
                                  std::format("passes beyond {}",
                                              into.product.samples_per_pixel))))
                      : into.fold->Begin(member.figures.number, head->ranges,
                                         head->floats);
  if (!begun.has_value()) {
    return std::unexpected(std::format("a film of {} that does not fold: {}",
                                       into.product.file,
                                       begun.error().message()));
  }
  into.arriving = std::move(head->ranges);
  return {};
}

std::expected<void, Fault> FramePasses::Take(
    Member& member, std::span<const std::byte> payload) {
  const auto chunk = remote::ReadFilmChunk(payload);
  if (!chunk.has_value()) {
    return std::unexpected(Fault(chunk.error().message()));
  }
  const auto film = FilmOf(chunk->product);
  if (!film.has_value()) {
    return std::unexpected(film.error());
  }
  ProductFilm& into = **film;
  if (into.fold == nullptr) {
    return std::unexpected(
        std::format("a chunk of {} that was not let go", into.product.file));
  }
  const std::uint64_t before = into.fold->folded().passes();
  const auto start = (*pace_->clock)();
  const auto whole = into.fold->Fold(member.figures.number, chunk->bytes);
  into.folding += (*pace_->clock)() - start;
  if (!whole.has_value()) {
    return std::unexpected(std::format("a chunk of a film of {}: {}",
                                       into.product.file,
                                       whole.error().message()));
  }
  if (*whole) {
    Folded(member, into, chunk->product, before);
  }
  return {};
}

void FramePasses::Folded(Member& member, ProductFilm& into,
                         remote::ProductFrame product, std::uint64_t before) {
  const std::uint32_t number = member.figures.number;
  UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} of {} passes, {} films, from {}",
                  into.product.file, into.fold->folded().passes(),
                  into.product.samples_per_pixel, into.fold->films(),
                  member.Name());
  into.ledger->Folded(number, into.arriving);
  NodeMeasures& measures = measures_->TakingOf(member).measures;
  measures.passes += into.arriving.passes();
  ++measures.films;
  measures_->Measure(member, into);
  measures_->Cost(member, into);
  into.progress.Folded(number, into.fold->folded().passes() - before);
  if (product.product == shown_ && shown_film_.has_value()) {
    shown_film_.value().Show(into.fold->film());
  }
  Advance();
  GrantNext(into);
  if (into.IsDone() && into.ended == ProductFilm::Told::kNo) {
    End(into);
  }
}

void FrameMeasures::Measure(const Member& member, ProductFilm& film) {
  const auto now = (*pace_->clock)();
  const auto since = film.since.try_emplace(member.figures.number, now).first;
  const std::chrono::duration<double> elapsed = now - since->second;
  since->second = now;
  if (film.arriving.passes() == 0 || elapsed.count() <= 0.0) {
    return;
  }
  const double rate =
      static_cast<double>(film.arriving.passes()) / elapsed.count();
  pace_->rates[{member.figures.number, film.figures.product}] = rate;
  Taking& taking = TakingOf(member);
  taking.rated_passes += film.arriving.passes();
  taking.rated_seconds += elapsed.count();
  UMBRA_LOG_DEBUG(kCluster, "rate: {}, product {}, {:.3g} passes/s",
                  member.Name(), film.figures.product, rate);
}

void FrameMeasures::Cost(Member& member, const ProductFilm& film) {
  const std::chrono::duration<double> cost = (*pace_->clock)() - film.granted;
  member.film_costs.Add(film.figures.product, cost);
  Taking& taking = TakingOf(member);
  taking.film_seconds += cost.count();
  taking.fold_seconds += film.folding.count();
  ++taking.films_timed;
  Retime();
}

void FrameMeasures::Retime() {
  const auto live = static_cast<std::size_t>(
      std::ranges::count_if(members_->accepted(), &Member::IsLive));
  for (Member* const member : members_->accepted()) {
    const auto cost = member->film_costs.PerInterval();
    if (!member->IsLive() || !cost.has_value()) {
      continue;
    }
    const FilmInterval chosen = FilmIntervalOf(*cost, live);
    if (chosen.interval != member->film_interval.interval) {
      LogInterval(*member, chosen);
    }
    member->film_interval = chosen;
    NoteHeld(TakingOf(*member), chosen);
  }
}

void FrameMeasures::LogInterval(const Member& member,
                                const FilmInterval& chosen) {
  const std::string held = chosen.IsHeld() ? std::format(", held from {:.3g} s",
                                                         chosen.wanted.count())
                                           : std::string();
  UMBRA_LOG_DEBUG(kCluster,
                  "film interval: {}, film cost {:.3g} s, {} {}, T {:.3g} s{}",
                  member.Name(), chosen.cost.count(), chosen.render_nodes,
                  chosen.render_nodes == 1 ? "render node" : "render nodes",
                  chosen.interval.count(), held);
}

std::expected<void, Fault> FramePasses::Hear(
    const Member& member, std::span<const std::byte> payload) {
  const auto heartbeat = remote::ReadHeartbeat(payload);
  if (!heartbeat.has_value()) {
    return std::unexpected(Fault(heartbeat.error().message()));
  }
  if (heartbeat->frame != frame_) {
    return {};
  }
  const std::size_t products =
      std::min(heartbeat->finished.size(), films_->size());
  for (std::size_t index = 0; index < products; ++index) {
    films_->at(index)->progress.Heard(member.figures.number,
                                      heartbeat->finished.at(index));
  }
  return {};
}

void FramePasses::Advance() {
  while (shown_ < films_->size()) {
    ProductFilm& film = *films_->at(shown_);
    if (turn_ == Turn::kWaiting) {
      StartShowing(film);
    }
    if (!film.IsDone()) {
      return;
    }
    static_cast<void>(film.phase->Finish());
    shown_film_.reset();
    turn_ = Turn::kWaiting;
    ++shown_;
  }
}

void FramePasses::StartShowing(const ProductFilm& film) {
  turn_ = Turn::kShowing;
  film.phase->ShowLine();
  if (display_ == nullptr) {
    return;
  }
  // Its films not yet free, it shows once its first film folds.
  FilmDisplay& shown =
      shown_film_.emplace(*display_, film.product, film.slots, film.layout);
  if (film.fold != nullptr && film.fold->folded().passes() > 0) {
    shown.Show(film.fold->film());
  }
}

}  // namespace umbra::coordinator
