// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node hands out a frame's passes in blocks, and folds them
// from the partial films that hold them. See frame_passes.h.
//
// 1. Handing out a block. A render node asks for a block of the frame:
//    a. The coordinator node answers with passes of the oldest product that has
//       passes to hand out. Returned passes go first. BlockSize gives how
//       many.
//    b. When no product has passes to hand out, the request waits. The
//       coordinator node serves it again when passes return, or when a product
//       frame ends.
// 2. Folding a film. A render node sends its passes back as a partial
//    film. The coordinator node receives one film of a product at a time:
//    a. A film waits until the product film is started and no other film
//       of the product is granted. Then the coordinator node grants it.
//    b. The film's header starts the fold, when the render node holds
//       every pass it names. Each chunk that follows is added into the
//       product film.
//    c. After the last chunk, the render node no longer holds those
//       passes. The coordinator node measures the render node's rate from the
//       film, and grants the next film.
//    d. When every pass of the product is folded, the product frame ends.
//       The coordinator node sends every render node an empty block to say so.
// 3. Losing a render node. A render node that is gone returns the passes
//    it held:
//    a. The coordinator node drops the film the render node was sending, and
//       grants the next film.
//    b. The coordinator node forgets the films and the block request of that
//       render node that waited.

#include "frame_passes.h"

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
#include <utility>
#include <vector>

#include "film_display.h"
#include "frame_measures.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"

namespace umbra::coordinator::run {
namespace {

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

// The T that a block carries for the chosen `interval`: its T, to the
// nanosecond, as the protocol holds it.
std::chrono::nanoseconds BlockIntervalOf(const FilmInterval& interval) {
  return std::chrono::round<std::chrono::nanoseconds>(interval.interval);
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
    if (index.Position() >= product_films_->size()) {
      return std::unexpected(
          Error(ErrorCode::kInternal,
                std::format("{} products, films reserved for {}",
                            product_frames_->size(), product_films_->size())));
    }
    product_frame.product_film = &product_films_->at(index.Position());
    if (auto started = product_frame.product_film->Start(product_frame.layout);
        !started.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInternal,
                std::format("{}: {}", product_frame.product.file,
                            started.error().message())));
    }
    if (auto resumed = Resumed(product_frame); !resumed.has_value()) {
      return resumed;
    }
  }
  AnswerWaiting();
  return {};
}

std::expected<void, Error> FramePasses::Resumed(
    ProductFrameState& product_frame) {
  if (product_frame.resumed == nullptr) {
    return {};
  }
  if (auto resumed = product_frame.product_film->Resume(
          product_frame.resumed->ranges, ResumedFilmOf(product_frame));
      !resumed.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInternal, std::format("{}: {}", product_frame.product.file,
                                          resumed.error().message())));
  }
  if (product_frame.figures.product == shown_ && shown_film_.has_value()) {
    shown_film_.value().Show(product_frame.product_film->film());
  }
  if (product_frame.IsDone() &&
      product_frame.ended == ProductFrameState::Told::kNo) {
    End(product_frame);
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
    if (product_frames_->at(film.product.product.Position())->product_film ==
        nullptr) {
      waiting_.push_back(film);
      continue;
    }
    Ready(*sender, film.product);
  }
}

base::quantity::PassTotal FramePasses::ReturnHeld(const Member& member) {
  const base::identity::RenderNodeId number = member.figures.number;
  base::quantity::PassTotal passes;
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    const contract::film::PassRanges returned =
        product_frame->ledger->Return(number);
    passes += base::quantity::TotalOf(returned.passes());
    if (returned.passes() > base::quantity::PassCount()) {
      UMBRA_LOG_DEBUG(kCluster, "returned: {}, {} passes of {}", member.Name(),
                      returned.passes(), product_frame->product.file);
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

std::expected<base::quantity::PassTotal, Fault> FramePasses::ReturnLost(
    const Member& member, std::span<const std::byte> payload) {
  const auto lost = network::protocol::ReadPassesLost(payload);
  if (!lost.has_value()) {
    return std::unexpected(Fault(lost.error().message()));
  }
  if (lost->product.frame != frame_) {
    return base::quantity::PassTotal();
  }
  auto product_frame = ProductFrameOf(lost->product);
  if (!product_frame.has_value()) {
    return std::unexpected(product_frame.error());
  }
  // The passes of the film arriving from the render node fold with it, so
  // no device lost them. Returning them would hand them out twice.
  if (const contract::film::ProductFilm* const film =
          (*product_frame)->product_film;
      film != nullptr &&
      contract::film::Without(lost->ranges,
                              film->ArrivingFrom(member.figures.number))
              .passes() != lost->ranges.passes()) {
    return std::unexpected(
        std::format("passes lost of {} that its film arriving holds",
                    (*product_frame)->product.file));
  }
  const contract::film::PassRanges returned =
      (*product_frame)->ledger->Return(member.figures.number, lost->ranges);
  (*product_frame)->progress.Dropped(member.figures.number, lost->finished);
  UMBRA_LOG_DEBUG(kCluster, "lost: {}, {} passes of {} returned", member.Name(),
                  returned.passes(), (*product_frame)->product.file);
  AnswerWaitingRequests();
  return base::quantity::TotalOf(returned.passes());
}

std::expected<void, Fault> FramePasses::Answer(
    Member& member, std::span<const std::byte> payload) {
  const auto request = network::protocol::ReadPassRequest(payload);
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

ProductFrameState* UMBRA_NULLABLE FramePasses::HandBlock(Member& member) {
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       *product_frames_) {
    if (product_frame->ended == ProductFrameState::Told::kYes) {
      continue;
    }
    const contract::film::PassBatch passes = product_frame->ledger->Take(
        member.figures.number, BlockSize(member, *product_frame));
    if (!passes.IsEmpty()) {
      Hand(member, *product_frame, passes);
      return product_frame.get();
    }
  }
  return nullptr;
}

void FramePasses::SendEnd(Member& member,
                          const ProductFrameState& product_frame) {
  const std::chrono::nanoseconds interval =
      BlockIntervalOf(member.film_interval);
  members_->Send(member, network::protocol::PassBlock{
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

base::quantity::PassCount FramePasses::BlockSize(
    const Member& member, const ProductFrameState& product_frame) const {
  const auto rate =
      pace_->rates.find({member.figures.number, product_frame.figures.product});
  if (rate == pace_->rates.end()) {
    return base::quantity::PassCount(std::max<std::uint32_t>(
        member.fit.value_or(
            static_cast<std::uint32_t>(member.figures.devices.size())),
        1));
  }
  const double passes =
      std::floor(rate->second * member.film_interval.interval.count());
  constexpr auto kMost =
      static_cast<double>(std::numeric_limits<std::uint32_t>::max());
  return base::quantity::PassCount(
      static_cast<std::uint32_t>(std::clamp(passes, 1.0, kMost)));
}

void FramePasses::Hand(Member& member, ProductFrameState& product_frame,
                       contract::film::PassBatch passes) {
  const base::identity::RenderNodeId number = member.figures.number;
  const auto now = (*pace_->clock)();
  product_frame.since.try_emplace(number, now);
  const auto rate = pace_->rates.find({number, product_frame.figures.product});
  const FilmInterval& interval = member.film_interval;
  UMBRA_LOG_DEBUG(
      kCluster,
      "assign: {}, frame {}, product {}, passes {} to {}, {}, T {:.3g} s; "
      "{} left",
      member.Name(), frame_, product_frame.figures.product, passes.first,
      passes.end,
      rate == pace_->rates.end()
          ? std::string("no rate yet")
          : std::format("at {:.3g} passes/s", rate->second),
      interval.interval.count(), product_frame.ledger->PassesLeft());
  FrameMeasures::CountInterval(measures_->TakingOf(member), interval);
  members_->Send(member, network::protocol::PassBlock{
                             .product =
                                 {
                                     .frame = frame_,
                                     .product = product_frame.figures.product,
                                 },
                             .passes = passes,
                             .film_interval = BlockIntervalOf(interval),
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
  auto begun = into.ledger->IsHolding(member.figures.number, head->ranges)
                   ? into.product_film->Begin(member.figures.number,
                                              head->ranges, head->floats)
                   : std::expected<void, Error>(std::unexpected(
                         Error(ErrorCode::kInvalidArgument,
                               "passes its render node does not hold")));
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
  const base::quantity::PassCount before = into.product_film->folded().passes();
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
    Folded(member, into, chunk->product, before);
  }
  return {};
}

void FramePasses::Folded(Member& member, ProductFrameState& into,
                         network::protocol::ProductFrame product,
                         base::quantity::PassCount before) {
  const base::identity::RenderNodeId number = member.figures.number;
  UMBRA_LOG_DEBUG(kCluster, "fold: {}, {} of {} passes, {} films, from {}",
                  into.product.file, into.product_film->folded().passes(),
                  into.product.samples_per_pixel, into.product_film->films(),
                  member.Name());
  into.ledger->Folded(number, into.arriving);
  NodeMeasures& measures = measures_->TakingOf(member).measures;
  measures.passes += base::quantity::TotalOf(into.arriving.passes());
  measures.films += contract::film::PartialFilmCount(1);
  measures_->Measure(member, into);
  measures_->Cost(member, into);
  into.progress.Folded(number, into.product_film->folded().passes() - before);
  if (product.product == shown_ && shown_film_.has_value()) {
    shown_film_.value().Show(into.product_film->film());
  }
  Advance();
  GrantNext(into);
  if (into.IsDone() && into.ended == ProductFrameState::Told::kNo) {
    End(into);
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

void FramePasses::Advance() {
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
  if (display_ == nullptr) {
    return;
  }
  // A product film not started, or with no pass folded, shows after its
  // first fold.
  FilmDisplay& shown =
      shown_film_.emplace(*display_, product_frame.product, product_frame.slots,
                          product_frame.layout);
  if (product_frame.product_film != nullptr &&
      product_frame.product_film->folded().passes() >
          base::quantity::PassCount()) {
    shown.Show(product_frame.product_film->film());
  }
}

}  // namespace umbra::coordinator::run
