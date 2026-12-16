// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator hands out a frame's passes in blocks, and folds them
// from the partial films that hold them. See frame_passes.h.
//
// 1. Handing out a block. A render node asks for a block of the frame:
//    a. The coordinator answers with passes of the oldest product that has
//       passes to hand out. Returned passes go first. BlockSize gives how
//       many.
//    b. When no product has passes to hand out, the request waits. The
//       coordinator serves it again when passes return, or when a product
//       frame ends.
// 2. Folding a film. A render node sends its passes back as a partial
//    film. The coordinator receives one film of a product at a time:
//    a. A film waits until the product film is started and no other film
//       of the product is granted. Then the coordinator grants it.
//    b. The film's header starts the fold. Each chunk that follows is
//       added into the product film.
//    c. After the last chunk, the render node no longer holds those
//       passes. The coordinator measures the render node's rate from the
//       film, and grants the next film.
//    d. When every pass of the product is folded, the product frame ends.
//       The coordinator sends every render node an empty block to say so.
// 3. Losing a render node. A render node that is gone returns the passes
//    it held:
//    a. The coordinator drops the film the render node was sending, and
//       grants the next film.
//    b. The coordinator forgets the films and the block request of that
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
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/film_interval.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/coordinator/product_film.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/render_product.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

}  // namespace

bool FramePasses::IsStopping() const {
  return control_ != nullptr && control_->requested() != render::RunStop::kNone;
}

std::expected<void, Error> FramePasses::StartFree() {
  for (std::size_t index = 0; index < films_->size(); ++index) {
    ProductFrameState& film = *films_->at(index);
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

std::expected<void, Error> FramePasses::Resumed(ProductFrameState& film) {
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
  if (film.IsDone() && film.ended == ProductFrameState::Told::kNo) {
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

std::uint64_t FramePasses::ReturnHeld(const Member& member) {
  const std::uint32_t number = member.figures.number;
  std::uint64_t passes = 0;
  for (const std::unique_ptr<ProductFrameState>& film : *films_) {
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
  for (const std::unique_ptr<ProductFrameState>& film : *films_) {
    if (film->ended == ProductFrameState::Told::kYes &&
        told_ended_.emplace(member.figures.number, film->figures.product)
            .second) {
      SendEnd(member, *film);
    }
  }
}

ProductFrameState* UMBRA_NULLABLE FramePasses::HandBlock(Member& member) {
  for (const std::unique_ptr<ProductFrameState>& film : *films_) {
    if (film->ended == ProductFrameState::Told::kYes) {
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

void FramePasses::SendEnd(Member& member, const ProductFrameState& film) {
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
                                     const ProductFrameState& film) const {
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

void FramePasses::Hand(Member& member, ProductFrameState& film,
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

void FramePasses::End(ProductFrameState& film) {
  film.ended = ProductFrameState::Told::kYes;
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

std::expected<ProductFrameState*, Fault> FramePasses::FilmOf(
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
  ProductFilm& fold = *films_->at(product.product)->fold;
  if (fold.Ready(member.figures.number) == ProductFilm::Answer::kWait) {
    return;
  }
  Grant(member, product);
}

void FramePasses::Grant(Member& member, remote::ProductFrame product) {
  ProductFrameState& film = *films_->at(product.product);
  film.granted = (*pace_->clock)();
  film.folding = {};
  members_->Send(member, remote::FilmGrant{.product = product});
}

void FramePasses::GrantNext(const ProductFrameState& film) {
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
  ProductFrameState& into = **film;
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
  ProductFrameState& into = **film;
  if (into.fold == nullptr) {
    return std::unexpected(
        std::format("a chunk of {} that was not let go", into.product.file));
  }
  const std::uint32_t before = into.fold->folded().passes();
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

void FramePasses::Folded(Member& member, ProductFrameState& into,
                         remote::ProductFrame product, std::uint32_t before) {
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
  if (into.IsDone() && into.ended == ProductFrameState::Told::kNo) {
    End(into);
  }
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
    ProductFrameState& film = *films_->at(shown_);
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

void FramePasses::StartShowing(const ProductFrameState& film) {
  turn_ = Turn::kShowing;
  film.phase->ShowLine();
  if (display_ == nullptr) {
    return;
  }
  // A product film not started, or with no pass folded, shows after its
  // first fold.
  FilmDisplay& shown =
      shown_film_.emplace(*display_, film.product, film.slots, film.layout);
  if (film.fold != nullptr && film.fold->folded().passes() > 0) {
    shown.Show(film.fold->film());
  }
}

}  // namespace umbra::coordinator
