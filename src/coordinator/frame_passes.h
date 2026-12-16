// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The passes of one frame of a run, from the block that hands each out to
// the partial film that folds it. The frame's rounds, which act on the
// messages that carry them, are frame_run.h's; what is measured of each
// render node, frame_measures.h's.
//
// A block request is answered from the oldest product with passes to hand
// out, returned passes first, a block sized by the render node's rate on
// the product and its T (include/umbra/coordinator/film_interval.h). A
// film due is let go one at a time per product
// (include/umbra/coordinator/product_film.h), once the frame before's write
// has freed the product film (frame_write.h), and folds chunk by chunk
// as it arrives. A render node lost, or that leaves, returns the passes it
// held.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "film_display.h"
#include "frame_measures.h"
#include "frame_write.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/coordinator/product_film.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/display.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// What was wrong with a message of an accepted render node, which loses
// that render node and not the run (see Losses and leaving in
// include/umbra/coordinator/coordinator.h): the reason its loss gives.
using Fault = std::string;

// The passes of one frame of the run, handed out and folded.
class FramePasses {
 public:
  // The passes of frame `frame` of `films`, handed to the render nodes of
  // `members`, its product films given from `folds` as `previous`, the
  // write of the frame before, frees them, its blocks sized by `pace`, its
  // hand-out stopped as `control`, if any, asks, shown on `display`, if
  // any, and measured into `measures`; all outlive it.
  // NOLINTNEXTLINE(readability-function-size): the frame's inputs.
  FramePasses(
      std::uint32_t frame, Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<std::unique_ptr<ProductFrameState>>& films
          UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<ProductFilm>& folds UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const FilmRelease& previous UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Pace& pace UMBRA_LIFETIME_CAPTURE_BY_THIS,
      render::RunControl* UMBRA_NULLABLE control UMBRA_LIFETIME_CAPTURE_BY_THIS,
      render::Display* UMBRA_NULLABLE display UMBRA_LIFETIME_CAPTURE_BY_THIS,
      FrameMeasures& measures UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame),
        members_(&members),
        films_(&films),
        folds_(&folds),
        previous_(&previous),
        pace_(&pace),
        control_(control),
        display_(display),
        measures_(&measures) {}

  // Starts each product whose product film the frame before's write
  // has freed, on that product film, then answers the films that
  // waited for them. Fails with kInternal for a product the reservation
  // did not see, and as ProductFilm::Start does for a frame larger than it
  // reserved.
  [[nodiscard]] std::expected<void, core::Error> StartFree();

  // Has every pass `member`, gone, held of each product frame return, drops
  // its film arriving, if any, lets the next film waiting go, takes its
  // unsent passes off the progress, and forgets what it waited for; gives
  // the passes that returned.
  [[nodiscard]] std::uint64_t ReturnHeld(const Member& member);

  // Answers `member`'s block request, unless it is of another frame, which
  // waits for its own: see Serve. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Answer(
      Member& member, std::span<const std::byte> payload);

  // Serves the requests that waited, in the order they came; those it
  // cannot answer wait on.
  void AnswerWaitingRequests();

  // A film of a product frame is due on `member`: lets it go at once when
  // the product film is free, else once those before it have folded;
  // a film of a product whose product film the frame before's write still holds
  // waits for them. Fails when it does not decode or is not of a product
  // of this frame.
  [[nodiscard]] std::expected<void, Fault> Authorize(
      Member& member, std::span<const std::byte> payload);

  // Begins a partial film of `member`, from its header: it must fit its
  // product, hold no pass folded before, and have been let go; fails
  // otherwise, or when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Begin(
      const Member& member, std::span<const std::byte> payload);

  // Folds the next chunk of a partial film of `member`; once the film is
  // whole, measures the render node's rate from it, and lets the next film
  // of the product go, if one waits. Fails when it does not decode, or does
  // not fold: of no film let go, or beyond its film.
  [[nodiscard]] std::expected<void, Fault> Take(
      Member& member, std::span<const std::byte> payload);

  // A heartbeat of `member`: counts the passes it says it has finished of
  // each product frame of this frame into their progress; one of another
  // frame counts nothing. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Hear(
      const Member& member, std::span<const std::byte> payload);

  // Moves the display and the progress lines on to the oldest product frame
  // not yet whole: shows its line and its film, if any is folded yet, after
  // ending those of each product frame before it that is whole.
  void Advance();

  // Whether the run has been asked to stop, suspended or cancelled.
  [[nodiscard]] bool IsStopping() const;

  // Drops the requests that waited, as the run starts suspending.
  void DropWaitingRequests() { waiting_requests_.clear(); }

 private:
  // Has `film`, whose films have just started, hold the film of the
  // checkpoint it resumes from, if any, shown on the display when it is
  // the product frame shown, and ends it when that holds every pass.
  // Fails with kInternal when the checkpoint's film does not fit.
  [[nodiscard]] std::expected<void, core::Error> Resumed(
      ProductFrameState& film);

  // Answers the films ready that waited for their product films, now
  // started; those whose product films are not yet wait on.
  void AnswerWaiting();

  // Answers a block request of `member` with passes of the oldest product
  // that has passes to hand out, returned passes first, as many as
  // BlockSize gives: a product whose passes are all handed out, but not
  // yet folded, holds up no request, and the render node's devices move
  // on to the next, to come back to it if passes of it return. A product
  // folded whole that `member` was not told of, as it joined after it
  // ended, is told first (an empty block). When no product has passes to
  // hand out, the request waits: for passes returned by a render node
  // lost or leaving, or for the next frame. A run asked to stop answers
  // none, from the moment it is asked.
  void Serve(Member& member);

  // Tells `member` of each product of the frame ended that it was not told
  // of, as it joined after the end went to every render node.
  void TellEnded(Member& member);

  // Hands `member` a block of the oldest product with passes to hand out;
  // gives that product frame's state, null when none has passes.
  ProductFrameState* UMBRA_NULLABLE HandBlock(Member& member);

  // Tells `member` that `film`'s product frame has no pass left: an empty
  // block of it, which ends its feed there.
  void SendEnd(Member& member, const ProductFrameState& film);

  // The passes `member` renders in its T at its rate on `film`'s product, at
  // least 1; without a rate, one per device that fit the frame, as its
  // kCommitted says, or per device before it says. The ledger cuts it to
  // the passes left.
  [[nodiscard]] std::uint32_t BlockSize(const Member& member,
                                        const ProductFrameState& film) const;

  // Hands `passes` of `film`'s product frame to `member`, with its T,
  // which the frame's measures of it count. The render node's first block
  // of it starts the measure of its rate.
  void Hand(Member& member, ProductFrameState& film, device::PassBatch passes);

  // Every pass of `film`'s product frame is folded, so none can come back:
  // tells every render node that it has none left of it (an empty block),
  // which ends its feed of that product alone, and serves the requests
  // that waited. A render node that has not committed the frame yet may
  // drop the block, its feeds not begun: Serve tells it again as it asks.
  void End(ProductFrameState& film);

  // The film of the product frame `product`; fails when it is not of this
  // frame.
  [[nodiscard]] std::expected<ProductFrameState*, Fault> FilmOf(
      remote::ProductFrame product) const;

  // `member`'s film of `product`, whose films are started, is ready: lets
  // it go now, or once those before it have folded.
  void Ready(Member& member, remote::ProductFrame product);

  // Lets `member` send its film of `product`: its cost runs from now.
  void Grant(Member& member, remote::ProductFrame product);

  // Lets the next film of `film`'s product go, if one waits and none is
  // granted.
  void GrantNext(const ProductFrameState& film);

  // A film of `product` from `member`, `into`'s, has folded whole into it,
  // which held `before` passes: its passes are no more `member`'s to hold;
  // measures the render node's rate and the film's cost from it, counts it
  // into the progress and the display, lets the next film of the product
  // go, if one waits, and ends the product frame once every pass of it is
  // folded.
  void Folded(Member& member, ProductFrameState& into,
              remote::ProductFrame product, std::uint32_t before);

  // Shows `film`'s line, and its film on the display, if any, with what is
  // folded of it so far.
  void StartShowing(const ProductFrameState& film);

  // A film ready whose product film the frame before's write still
  // held: whose, and of which product frame.
  struct WaitingFilm {
    std::uint32_t sender = 0;
    remote::ProductFrame product;
  };

  std::uint32_t frame_;
  Members* members_;
  std::vector<std::unique_ptr<ProductFrameState>>* films_;
  std::vector<ProductFilm>* folds_;
  const FilmRelease* previous_;
  Pace* pace_;
  // What asks the run to stop; null for none.
  render::RunControl* UMBRA_NULLABLE control_;
  render::Display* UMBRA_NULLABLE display_;
  FrameMeasures* measures_;
  // The films ready of products whose films the frame before's write
  // still held, in the order they came.
  std::vector<WaitingFilm> waiting_;
  // The render nodes whose block request waits, by number, in the order
  // they asked.
  std::vector<std::uint32_t> waiting_requests_;
  // The products, by index, whose end a render node, by number, was told
  // of once its feeds of the frame had begun.
  std::set<std::pair<std::uint32_t, std::uint32_t>> told_ended_;
  // The index of the product frame shown: its line, and its film on the
  // display, if any.
  std::size_t shown_ = 0;
  // Whether that product frame's line and film are shown yet.
  enum class Turn : std::uint8_t { kWaiting, kShowing };
  Turn turn_ = Turn::kWaiting;
  // Its film on the display, while it shows; none without a display.
  std::optional<FilmDisplay> shown_film_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
