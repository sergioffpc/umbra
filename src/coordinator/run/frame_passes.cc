// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node hands out the passes of a frame, and folds the films
// that bring them back. See src/coordinator/run/frame_passes.h.
//
// 1. A zone request:
//    a. Go through the products in order, and ask each ledger for a zone of as
//       much work as ZoneWork says, with every pass left of its image tiles.
//       Image tiles that came back go first.
//    b. When no ledger has any, keep the request. Answer it again when passes
//       come back, or when a product ends.
// 2. A film, one at a time per product:
//    a. When the render node has one ready, grant it once the product film is
//       free and no other film is granted.
//    b. When its header comes, check that the render node holds every pass that
//       it names. So no pass can count twice.
//    c. Fold each chunk as it comes.
//    d. After the last chunk, note the passes as folded, measure the render
//       node, and grant the next film.
//    e. When every pass of the product is folded, end the product.
// 3. A render node that is gone:
//    a. Take its passes back, product by product.
//    b. Drop the film that it was sending, and grant the next one.
//    c. Forget its films and its request that waited.

#include "frame_passes.h"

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
#include <utility>
#include <vector>

#include "film_display.h"
#include "frame_measures.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/share_by_rate.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/coordinator/run/product_progress.h"
#include "umbra/network/protocol/named_figures.h"
#include "umbra/network/protocol/protocol.h"

namespace umbra::coordinator::run {
namespace {

// The small image of the learning phase through the camera of `product`,
// product number `index`, of `pixels`. Fails when `pixels` does not cover
// the small image's data window.
std::expected<SmallImage, Fault> SmallImageOf(
    const contract::product::RenderProduct& product,
    base::quantity::ProductIndex index, std::vector<float> pixels) {
  SmallImage small{
      .image =
          contract::pass::LearningImage(contract::product::ImageOf(product)),
      .pixels = std::move(pixels),
  };
  const contract::product::PixelWindow& window = small.image.window;
  if (small.pixels.size() !=
      static_cast<std::size_t>(std::max(window.width(), 0)) *
          static_cast<std::size_t>(std::max(window.height(), 0)) *
          contract::pass::kSmallImageChannels.Value()) {
    return std::unexpected(Fault(std::format(
        "a small image of product {} has {} floats, not those of {} × {} "
        "pixels",
        index, small.pixels.size(), window.width(), window.height())));
  }
  return small;
}

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Puts the live figures of `member`'s devices on the process's board, for
// the progress's device lines (include/umbra/base/machine/live_devices.h). The
// figures go by the devices' order at the join.
void PostDevicesOf(const Member& member,
                   std::span<const base::machine::LiveFigures> figures) {
  base::machine::PostLiveDevices(
      member.figures.number, member.figures.host,
      network::protocol::NamedFiguresOf(member.figures.devices, figures),
      std::chrono::steady_clock::now());
}

// The T that a zone carries for the chosen `interval`: its T, to the
// nanosecond, as the protocol holds it.
std::chrono::nanoseconds ZoneIntervalOf(const FilmInterval& interval) {
  return std::chrono::round<std::chrono::nanoseconds>(interval.interval);
}

// Whether the passes `lost` that `sender` says a device lost contradict the
// partial film arriving from it. The passes of that film fold with it, so no
// device lost them: the render node holds both, or returning the lost ones
// would hand out passes twice. Without a film arriving, lost passes beyond
// those the render node holds are folded already, and the ledger returns none
// of them.
//
// The lost passes are a message's, so they may be any number. Added to the
// film's, those of an image tile may be more than their count holds, and
// contract::film::Sum then gives no sum. They are then more than any render
// node holds, so they contradict the film too.
bool IsLosingItsArrivingFilm(const ProductFrameState& product_frame,
                             base::identity::RenderNodeId sender,
                             const contract::film::ZonePasses& lost) {
  if (product_frame.product_film == nullptr) {
    return false;
  }
  const contract::film::ZonePasses arriving =
      product_frame.product_film->ArrivingFrom(sender);
  if (arriving.IsEmpty()) {
    return false;
  }
  const std::optional<contract::film::ZonePasses> both =
      contract::film::Sum(arriving, lost);
  return !both.has_value() || !product_frame.ledger->IsHolding(sender, *both);
}

// The rate, in passes of image tiles per second, of a render node that renders
// `rate` passes of the whole image per second, of an image of `image` image
// tiles. A pass of the image is a pass of each of its image tiles. `rate` is a
// raw number, in passes of the whole image per second: the coordinator node
// measures its rates so (Rates). This is the boundary where a measured rate
// becomes the typed rate that the share by rate reads.
contract::pass::WorkRate WorkRateOf(double rate,
                                    base::quantity::ImageTileCount image) {
  return contract::pass::WorkRate(rate * static_cast<double>(image.Value()));
}

}  // namespace

bool FramePasses::IsStopping() const {
  return control_ != nullptr &&
         control_->requested() != checkpoint::RunStop::kNone;
}

std::expected<void, Error> FramePasses::StartFree() {
  for (base::quantity::ProductIndex index;
       index.Position() < product_frames_->size(); ++index) {
    ProductFrameState& product_frame = *product_frames_->at(index.Position());
    if (product_frame.product_film != nullptr || !previous_->IsFree(index)) {
      continue;
    }
    if (auto started = StartFilm(product_frame, *product_films_);
        !started.has_value()) {
      return started;
    }
    Resumed(product_frame);
  }
  AnswerWaiting();
  return {};
}

void FramePasses::Resumed(ProductFrameState& product_frame) {
  if (product_frame.resumed == nullptr) {
    return;
  }
  if (product_frame.figures.product == shown_ && shown_film_.has_value()) {
    shown_film_.value().Show(product_frame.product_film->film());
  }
  if (product_frame.IsDone() &&
      product_frame.ended == ProductFrameState::Told::kNo) {
    End(product_frame);
  }
}

void FramePasses::AnswerWaiting() {
  const std::vector<WaitingFilm> waiting = std::exchange(waiting_, {});
  for (const WaitingFilm& film : waiting) {
    Member* const sender = members_->Find(film.sender);
    if (sender == nullptr) {
      continue;
    }
    if (product_frames_->at(film.product.product.Position())->product_film ==
        nullptr) {
      waiting_.push_back(film);
      continue;
    }
    Ready(*sender, film.product);
  }
}

bool FramePasses::IsWaitingForItsTurn(const Member& member) const {
  const base::identity::RenderNodeId number = member.figures.number;
  bool waits = std::ranges::any_of(waiting_, [number](const WaitingFilm& film) {
    return film.sender == number;
  });
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    if (product_frame->product_film == nullptr) {
      continue;
    }
    if (product_frame->product_film->IsGranted(number)) {
      return false;
    }
    waits = waits || product_frame->product_film->IsWaiting(number);
  }
  return waits;
}

double FramePasses::ReturnHeld(const Member& member) {
  const base::identity::RenderNodeId number = member.figures.number;
  double passes = 0.0;
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    const contract::film::ZonePasses returned =
        product_frame->ledger->Return(number);
    passes += product_frame->ImagePassesOf(returned);
    if (!returned.IsEmpty()) {
      UMBRA_LOG_DEBUG(kCluster, "returned: {}, {:.3g} passes of {}",
                      member.Name(), product_frame->ImagePassesOf(returned),
                      product_frame->product.file);
    }
    product_frame->progress.Lost(number);
    if (product_frame->product_film != nullptr) {
      static_cast<void>(product_frame->product_film->Drop(number));
      GrantNext(*product_frame);
    }
  }
  std::erase_if(waiting_, [number](const WaitingFilm& film) {
    return film.sender == number;
  });
  std::erase(waiting_requests_, number);
  return passes;
}

std::expected<double, Fault> FramePasses::ReturnLost(
    const Member& member, std::span<const std::byte> payload) {
  const auto lost = network::protocol::ReadPassesLost(payload);
  if (!lost.has_value()) {
    return std::unexpected(Fault(lost.error().message()));
  }
  if (lost->product.frame != frame_) {
    return 0.0;
  }
  auto product_frame = ProductFrameOf(lost->product);
  if (!product_frame.has_value()) {
    return std::unexpected(product_frame.error());
  }
  if (IsLosingItsArrivingFilm(**product_frame, member.figures.number,
                              lost->passes)) {
    return std::unexpected(
        std::format("passes lost of {} that its film arriving holds",
                    (*product_frame)->product.file));
  }
  const contract::film::ZonePasses returned =
      (*product_frame)->ledger->Return(member.figures.number, lost->passes);
  (*product_frame)->progress.Dropped(member.figures.number, lost->finished);
  UMBRA_LOG_DEBUG(kCluster, "lost: {}, {:.3g} passes of {} returned",
                  member.Name(), (*product_frame)->ImagePassesOf(returned),
                  (*product_frame)->product.file);
  AnswerWaitingRequests();
  return (*product_frame)->ImagePassesOf(returned);
}

std::expected<void, Fault> FramePasses::Answer(
    Member& member, std::span<const std::byte> payload) {
  const auto request = network::protocol::ReadZoneRequest(payload);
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
  if (held_ == Held::kNo && HandZone(member) != nullptr) {
    return;
  }
  const base::identity::RenderNodeId number = member.figures.number;
  UMBRA_LOG_DEBUG(kCluster,
                  "assign: {}, frame {}, no pass left; the request waits",
                  member.Name(), frame_);
  if (std::ranges::find(waiting_requests_, number) == waiting_requests_.end()) {
    waiting_requests_.push_back(number);
  }
}

void FramePasses::TellEnded(Member& member) {
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    if (product_frame->ended == ProductFrameState::Told::kYes &&
        told_ended_
            .emplace(member.figures.number, product_frame->figures.product)
            .second) {
      SendEnd(member, *product_frame);
    }
  }
}

ProductFrameState* UMBRA_NULLABLE FramePasses::HandZone(Member& member) {
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    if (product_frame->ended == ProductFrameState::Told::kYes) {
      continue;
    }
    const contract::pass::TakenZone taken = TakeZone(member, *product_frame);
    if (!taken.IsEmpty()) {
      Hand(member, *product_frame, taken);
      return product_frame.get();
    }
  }
  return nullptr;
}

void FramePasses::SendEnd(Member& member,
                          const ProductFrameState& product_frame) {
  const std::chrono::nanoseconds interval =
      ZoneIntervalOf(member.film_interval);
  members_->Send(member, network::protocol::HandedZone{
                             .product =
                                 {
                                     .frame = frame_,
                                     .product = product_frame.figures.product,
                                 },
                             .passes = {},
                             .film_interval = interval,
                         });
}

void FramePasses::AnswerWaitingRequests() {
  const std::vector<base::identity::RenderNodeId> waiting =
      std::exchange(waiting_requests_, {});
  for (const base::identity::RenderNodeId number : waiting) {
    if (Member* const member = members_->Find(number); member != nullptr) {
      Serve(*member);
    }
  }
}

contract::pass::TakenZone FramePasses::TakeZone(
    const Member& member, ProductFrameState& product_frame) {
  const base::quantity::PassCount passes = product_frame.ledger->NextPasses();
  if (passes == base::quantity::PassCount()) {
    return {};
  }
  return product_frame.ledger->TakeZone(
      member.figures.number, ZoneWork(member, product_frame, passes));
}

base::quantity::ImageTilePassTotal FramePasses::ZoneWork(
    const Member& member, const ProductFrameState& product_frame,
    base::quantity::PassCount passes) const {
  const base::quantity::ProductIndex product = product_frame.figures.product;
  const auto own = pace_->rates.find({member.figures.number, product});
  if (own == pace_->rates.end()) {
    return base::quantity::ImageTilePassTotal(
        std::uint64_t{product_frame.first_zone.Value()} * passes.Value());
  }
  const base::quantity::ImageTileCount image = product_frame.zone.size();
  const contract::pass::WorkRate rate = WorkRateOf(own->second, image);
  return std::min(
      contract::pass::WorkIn(rate, member.film_interval.interval),
      contract::pass::ShareByRate(product_frame.ledger->PassesLeft(), rate,
                                  OtherTakersOf(member, product, image)));
}

contract::pass::OtherTakers FramePasses::OtherTakersOf(
    const Member& member, base::quantity::ProductIndex product,
    base::quantity::ImageTileCount image) const {
  contract::pass::OtherTakers others;
  // Their rates added up, in passes of the whole image per second.
  double together = 0.0;
  for (const Member* const other : members_->accepted()) {
    if (other == &member || !other->IsLive() || !other->HasFitDevice()) {
      continue;
    }
    others.count += contract::pass::TakerCount(1);
    const auto found = pace_->rates.find({other->figures.number, product});
    if (found != pace_->rates.end()) {
      others.rated += contract::pass::TakerCount(1);
      together += found->second;
    }
  }
  others.rate_together = WorkRateOf(together, image);
  return others;
}

void FramePasses::Hand(Member& member, ProductFrameState& product_frame,
                       const contract::pass::TakenZone& taken) {
  const base::identity::RenderNodeId number = member.figures.number;
  const auto now = (*pace_->clock)();
  product_frame.since.try_emplace(number, now);
  const auto rate = pace_->rates.find({number, product_frame.figures.product});
  const FilmInterval& interval = member.film_interval;
  UMBRA_LOG_DEBUG(
      kCluster,
      "assign: {}, frame {}, product {}, image tiles {} to {}, passes {} to "
      "{}, {}, T {:.3g} s; {} left",
      member.Name(), frame_, product_frame.figures.product, taken.zone.first,
      taken.zone.end, taken.passes.first, taken.passes.end,
      rate == pace_->rates.end()
          ? std::string("no rate yet")
          : std::format("at {:.3g} passes/s", rate->second),
      interval.interval.count(), product_frame.ledger->PassesLeft());
  FrameMeasures::CountInterval(measures_->TakingOf(member), interval);
  members_->Send(member, network::protocol::HandedZone{
                             .product =
                                 {
                                     .frame = frame_,
                                     .product = product_frame.figures.product,
                                 },
                             .zone = taken.zone,
                             .passes = taken.passes,
                             .film_interval = ZoneIntervalOf(interval),
                         });
}

void FramePasses::End(ProductFrameState& product_frame) {
  product_frame.ended = ProductFrameState::Told::kYes;
  for (Member* const member : members_->accepted()) {
    if (!member->IsLive()) {
      continue;
    }
    SendEnd(*member, product_frame);
    if (measures_->FitOf(*member).has_value()) {
      told_ended_.emplace(member->figures.number,
                          product_frame.figures.product);
    }
  }
  AnswerWaitingRequests();
}

std::expected<ProductFrameState*, Fault> FramePasses::ProductFrameOf(
    network::protocol::ProductFrame product) const {
  if (product.frame != frame_ ||
      product.product.Position() >= product_frames_->size()) {
    return std::unexpected(
        std::format("a film of frame {}, product {}, not rendering",
                    product.frame, product.product));
  }
  return product_frames_->at(product.product.Position()).get();
}

std::expected<void, Fault> FramePasses::Authorize(
    Member& member, std::span<const std::byte> payload) {
  const auto ready = network::protocol::ReadFilmReady(payload);
  if (!ready.has_value()) {
    return std::unexpected(Fault(ready.error().message()));
  }
  const auto product_frame = ProductFrameOf(ready->product);
  if (!product_frame.has_value()) {
    return std::unexpected(product_frame.error());
  }
  if ((*product_frame)->product_film == nullptr) {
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

void FramePasses::Ready(Member& member,
                        network::protocol::ProductFrame product) {
  contract::film::ProductFilm& product_film =
      *product_frames_->at(product.product.Position())->product_film;
  if (product_film.Ready(member.figures.number) ==
      contract::film::ProductFilm::Answer::kWait) {
    return;
  }
  Grant(member, product);
}

void FramePasses::Grant(Member& member,
                        network::protocol::ProductFrame product) {
  ProductFrameState& product_frame =
      *product_frames_->at(product.product.Position());
  product_frame.granted = (*pace_->clock)();
  product_frame.folding = {};
  members_->Send(member, network::protocol::FilmGrant{.product = product});
}

void FramePasses::GrantNext(const ProductFrameState& product_frame) {
  const std::optional<base::identity::RenderNodeId> next =
      product_frame.product_film->GrantNext();
  if (!next.has_value()) {
    return;
  }
  if (Member* const sender = members_->Find(*next); sender != nullptr) {
    Grant(*sender, {.frame = frame_, .product = product_frame.figures.product});
  }
}

std::expected<void, Fault> FramePasses::Begin(
    const Member& member, std::span<const std::byte> payload) {
  auto head = network::protocol::ReadFilmHead(payload);
  if (!head.has_value()) {
    return std::unexpected(Fault(head.error().message()));
  }
  const auto product_frame = ProductFrameOf(head->product);
  if (!product_frame.has_value()) {
    return std::unexpected(product_frame.error());
  }
  ProductFrameState& into = **product_frame;
  if (into.product_film == nullptr) {
    return std::unexpected(
        std::format("a film of {} that was not let go", into.product.file));
  }
  // The render node holds only passes the ledger handed it, and that no
  // film has folded. A film of any other pass would fold a pass another
  // render node holds, or one folded already.
  auto begun = into.ledger->IsHolding(member.figures.number, head->passes)
                   ? into.product_film->Begin(member.figures.number,
                                              head->passes, head->floats)
                   : std::expected<void, Error>(std::unexpected(
                         Error(ErrorCode::kInvalidArgument,
                               "passes its render node does not hold")));
  if (!begun.has_value()) {
    return std::unexpected(std::format("a film of {} that does not fold: {}",
                                       into.product.file,
                                       begun.error().message()));
  }
  into.arriving = std::move(head->passes);
  return {};
}

std::expected<void, Fault> FramePasses::Take(
    Member& member, std::span<const std::byte> payload) {
  const auto chunk = network::protocol::ReadFilmChunk(payload);
  if (!chunk.has_value()) {
    return std::unexpected(Fault(chunk.error().message()));
  }
  const auto product_frame = ProductFrameOf(chunk->product);
  if (!product_frame.has_value()) {
    return std::unexpected(product_frame.error());
  }
  ProductFrameState& into = **product_frame;
  if (into.product_film == nullptr) {
    return std::unexpected(
        std::format("a chunk of {} that was not let go", into.product.file));
  }
  const auto start = (*pace_->clock)();
  const auto whole =
      into.product_film->Fold(member.figures.number, chunk->bytes);
  into.folding += (*pace_->clock)() - start;
  if (!whole.has_value()) {
    return std::unexpected(std::format("a chunk of a film of {}: {}",
                                       into.product.file,
                                       whole.error().message()));
  }
  if (*whole) {
    Folded(member, into, chunk->product);
  }
  return {};
}

void FramePasses::Folded(Member& member, ProductFrameState& into,
                         network::protocol::ProductFrame product) {
  const base::identity::RenderNodeId number = member.figures.number;
  UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} of {} passes, {} films, from {}",
                  into.product.file, into.FoldedPasses(), into.wanted,
                  into.product_film->films(), member.Name());
  const base::quantity::ImageTilePassTotal folded =
      contract::film::ImageTilePasses(into.arriving);
  into.ledger->Folded(number, into.arriving);
  FrameMeasures::Taking& taking = measures_->TakingOf(member);
  taking.folded_passes += into.ImagePassesOf(into.arriving);
  taking.measures.passes = WholePassesOf(taking.folded_passes);
  taking.measures.films += contract::film::PartialFilmCount(1);
  measures_->Measure(member, into);
  measures_->Cost(member, into);
  into.progress.Folded(number, folded);
  if (product.product == shown_ && shown_film_.has_value()) {
    shown_film_.value().Show(into.product_film->film());
  }
  Advance();
  GrantNext(into);
  if (into.IsDone() && into.ended == ProductFrameState::Told::kNo) {
    End(into);
  } else {
    // Passes that a device lost wait for the film of the passes before them,
    // which may be this one (contract::pass::PassLedger).
    AnswerWaitingRequests();
  }
}

std::expected<void, Fault> FramePasses::Hear(
    const Member& member, std::span<const std::byte> payload) {
  const auto heartbeat = network::protocol::ReadHeartbeat(payload);
  if (!heartbeat.has_value()) {
    return std::unexpected(Fault(heartbeat.error().message()));
  }
  PostDevicesOf(member, heartbeat->devices);
  if (heartbeat->frame != frame_) {
    return {};
  }
  measures_->Heard(member, heartbeat->devices);
  const std::size_t products =
      std::min(heartbeat->finished.size(), product_frames_->size());
  for (std::size_t index = 0; index < products; ++index) {
    product_frames_->at(index)->progress.Heard(member.figures.number,
                                               heartbeat->finished.at(index));
  }
  return {};
}

void FramePasses::Release() {
  held_ = Held::kNo;
  BeginProgress();
  AnswerWaitingRequests();
}

void FramePasses::BeginProgress() {
  if (held_ == Held::kYes || progress_ == Progress::kBegun) {
    return;
  }
  progress_ = Progress::kBegun;
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    product_frame->phase = std::make_unique<base::diagnostic::ProgressPhase>(
        std::format("Rendering {}", product_frame->product.file), "spp",
        product_frame->wanted.Value(), base::diagnostic::ProgressRate::kShown,
        base::diagnostic::ProgressLine::kLater);
    product_frame->progress =
        ProductProgress(product_frame->zone.size(), product_frame->phase.get());
    if (product_frame->resumed != nullptr) {
      product_frame->progress.Resumed(
          contract::film::ImageTilePasses(product_frame->resumed->passes));
    }
  }
}

void FramePasses::Advance() {
  // The products of a held frame, or of a frame that no render node has
  // committed, have no progress line yet.
  if (progress_ == Progress::kNotBegun) {
    return;
  }
  while (shown_.Position() < product_frames_->size()) {
    ProductFrameState& product_frame = *product_frames_->at(shown_.Position());
    if (turn_ == Turn::kWaiting) {
      StartShowing(product_frame);
    }
    if (!product_frame.IsDone()) {
      return;
    }
    static_cast<void>(product_frame.phase->Finish());
    shown_film_.reset();
    turn_ = Turn::kWaiting;
    ++shown_;
  }
}

void FramePasses::StartShowing(const ProductFrameState& product_frame) {
  turn_ = Turn::kShowing;
  product_frame.phase->ShowLine();
  // A product frame that showed its small image during the learning phase
  // shows on as it is: no pass of it went out meanwhile.
  if (display_ == nullptr || shown_film_.has_value()) {
    return;
  }
  FilmDisplay& shown = OpenDisplay(product_frame);
  // A product film not started, or with no pass folded, shows after its
  // first fold, or its small image until then.
  const std::span<const float> film = FoldedFilmOf(product_frame);
  if (!film.empty() || shown.HasSmallImage()) {
    shown.Show(film);
  }
}

FilmDisplay& FramePasses::OpenDisplay(const ProductFrameState& product_frame) {
  FilmDisplay& shown =
      shown_film_.emplace(*display_, product_frame.product, product_frame.slots,
                          product_frame.layout);
  if (const auto small = small_images_.find(product_frame.product.camera_prim);
      small != small_images_.end()) {
    shown.Preview(small->second);
  }
  return shown;
}

std::span<const float> FramePasses::FoldedFilmOf(
    const ProductFrameState& product_frame) {
  if (product_frame.product_film == nullptr ||
      product_frame.product_film->folded().IsEmpty()) {
    return {};
  }
  return product_frame.product_film->film();
}

std::expected<void, Fault> FramePasses::ShowSmallImage(
    base::quantity::ProductIndex product, std::vector<float> pixels) {
  if (display_ == nullptr) {
    return {};
  }
  if (product.Position() >= product_frames_->size()) {
    return std::unexpected(
        Fault(std::format("a small image of product {}, of {}", product,
                          product_frames_->size())));
  }
  const contract::product::RenderProduct& traced =
      product_frames_->at(product.Position())->product;
  auto small = SmallImageOf(traced, product, std::move(pixels));
  if (!small.has_value()) {
    return std::unexpected(std::move(small.error()));
  }
  const auto [kept, added] =
      small_images_.insert_or_assign(traced.camera_prim, *std::move(small));
  if (shown_.Position() >= product_frames_->size()) {
    return {};
  }
  const ProductFrameState& showing = *product_frames_->at(shown_.Position());
  if (showing.product.camera_prim != traced.camera_prim) {
    return {};
  }
  FilmDisplay& shown =
      shown_film_.has_value() ? *shown_film_ : OpenDisplay(showing);
  shown.Preview(kept->second);
  shown.Show(FoldedFilmOf(showing));
  return {};
}

}  // namespace umbra::coordinator::run
