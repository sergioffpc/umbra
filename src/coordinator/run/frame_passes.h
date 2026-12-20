// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sample passes of one frame of a run. This file follows each pass from
// the block that hands it out to the partial film that folds it. The
// frame's rounds, which act on the messages, are in frame_run.h. What the
// coordinator node measures of each render node is in frame_measures.h.
//
// A block is a range of passes that the coordinator node hands one render node
// at once (include/umbra/coordinator/run/coordinator_node.h). The coordinator
// node answers a block request from the oldest product that has passes to hand
// out. Returned passes go first. The render node's rate on the product and
// its film interval T size the block
// (include/umbra/coordinator/run/film_interval.h).
//
// The coordinator node grants one partial film per product at a time
// (include/umbra/contract/film/product_film.h). It grants none until the
// write of the frame before has freed the product film (frame_write.h). A
// granted film folds chunk by chunk as it arrives. A render node that is
// lost, or that leaves, returns the passes it held. One whose GPU fails
// returns the passes the GPU lost.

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
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// What was wrong with a message of an accepted render node, as the reason
// its loss gives. A fault loses that render node, not the run. See Losses
// and leaving in include/umbra/coordinator/run/coordinator_node.h.
using Fault = std::string;

// The passes of one frame of the run, as the coordinator node hands them out
// and folds them.
class FramePasses {
 public:
  // The passes of frame `frame`, whose product frames are `product_frames`:
  // - the render nodes of `members` render them;
  // - each product film comes from `product_films` once `previous`, the write
  //   of the frame before, frees it;
  // - `pace` sizes the blocks;
  // - `control`, if any, stops the hand-out when the run is asked to stop;
  // - `display`, if any, shows the films;
  // - `measures` receives what the coordinator node measures of the frame.
  // Every argument outlives the object.
  // NOLINTNEXTLINE(readability-function-size): the frame's inputs.
  FramePasses(base::quantity::FrameIndex frame,
              Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::vector<std::unique_ptr<ProductFrameState>>& product_frames
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::vector<contract::film::ProductFilm>& product_films
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const FilmRelease& previous UMBRA_LIFETIME_CAPTURE_BY_THIS,
              Pace& pace UMBRA_LIFETIME_CAPTURE_BY_THIS,
              checkpoint::RunControl* UMBRA_NULLABLE control
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              image::Display* UMBRA_NULLABLE display
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              FrameMeasures& measures UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame),
        members_(&members),
        product_frames_(&product_frames),
        product_films_(&product_films),
        previous_(&previous),
        pace_(&pace),
        control_(control),
        display_(display),
        measures_(&measures) {}

  // Starts each product whose product film the write of the frame before
  // has freed. Then answers the films that waited for those product films.
  // Fails with kInternal for a product the reservation did not count.
  // Fails as ProductFilm::Start does for a frame larger than the
  // reservation.
  [[nodiscard]] std::expected<void, base::core::Error> StartFree();

  // Returns every pass that `member`, now gone, held of each product frame.
  // The coordinator node also:
  // - drops the film `member` was sending, if any, and grants the next
  //   film that waits;
  // - takes the passes `member` had not sent off the progress;
  // - forgets the films and the block request of `member` that waited.
  // Gives the number of passes returned.
  [[nodiscard]] base::quantity::PassTotal ReturnHeld(const Member& member);

  // Handles a loss of `member`: a device of it failed, and lost passes of
  // a product frame (kPassesLost). The passes of them `member` holds return,
  // and serve the requests that wait. Those it had finished come off the
  // progress. A loss of another frame returns nothing. Gives the number of
  // passes returned. Fails when the message does not decode, or names a
  // pass of the film arriving from `member`.
  [[nodiscard]] std::expected<base::quantity::PassTotal, Fault> ReturnLost(
      const Member& member, std::span<const std::byte> payload);

  // Answers `member`'s block request: see Serve. A request of another frame
  // gets no answer here, and waits for its own frame. Fails when the
  // request does not decode.
  [[nodiscard]] std::expected<void, Fault> Answer(
      Member& member, std::span<const std::byte> payload);

  // Serves the block requests that waited, in the order they came. A
  // request that still gets no block waits again.
  void AnswerWaitingRequests();

  // Handles a film ready of `member`: a partial film of a product frame is
  // due.
  // - When the product film is started, the coordinator node grants the film at
  //   once, or after the films before it have folded.
  // - When the write of the frame before still holds the product film, the
  //   film waits for it.
  // Fails when the message does not decode, or names no product of this
  // frame.
  [[nodiscard]] std::expected<void, Fault> Authorize(
      Member& member, std::span<const std::byte> payload);

  // Begins a partial film of `member` from its header. Fails when the
  // header does not decode, or when the film was not granted. Fails too
  // when the film holds a pass that `member` does not hold, or does not fit
  // its product.
  [[nodiscard]] std::expected<void, Fault> Begin(
      const Member& member, std::span<const std::byte> payload);

  // Folds the next chunk of a partial film of `member`. Once the film is
  // whole, measures the render node's rate from it. Then grants the next
  // film of the product, if one waits. Fails when the chunk does not
  // decode, or does not fold: no film was granted, or the chunk runs past
  // the end of its film.
  [[nodiscard]] std::expected<void, Fault> Take(
      Member& member, std::span<const std::byte> payload);

  // Handles a heartbeat of `member`. The heartbeat says how many passes the
  // render node has finished of each product frame. Those passes count into
  // the progress. A heartbeat of another frame counts nothing. Fails when
  // the heartbeat does not decode.
  [[nodiscard]] std::expected<void, Fault> Hear(
      const Member& member, std::span<const std::byte> payload);

  // Moves the display and the progress lines on to the oldest product frame
  // not yet whole. First ends the line of each whole product frame before
  // it. Then shows the line of that product frame, and its film once a pass
  // of it is folded.
  void Advance();

  // Whether the run has been asked to stop: to suspend, or to cancel.
  [[nodiscard]] bool IsStopping() const;

  // Drops the block requests that waited. The run calls it as it starts
  // suspending.
  void DropWaitingRequests() { waiting_requests_.clear(); }

 private:
  // Loads the checkpoint's film into `product_frame`, whose product film has
  // just started, when `product_frame` resumes from a checkpoint. The display
  // shows that film when `product_frame` is the product frame shown. Ends the
  // product frame when the checkpoint holds every pass of it. Fails with
  // kInternal when the checkpoint's film does not fit.
  [[nodiscard]] std::expected<void, base::core::Error> Resumed(
      ProductFrameState& product_frame);

  // Answers the films ready that waited for their product films to start.
  // A film whose product film has still not started waits on.
  void AnswerWaiting();

  // Answers a block request of `member`:
  // 1. The coordinator node tells `member` of each product that ended without
  //    `member` hearing of it (TellEnded).
  // 2. It hands `member` a block of the oldest product with passes to hand
  //    out. Returned passes go first, as many as BlockSize gives.
  // 3. When no product has passes to hand out, the request waits. Passes
  //    that a lost or leaving render node returns serve it, or the next
  //    frame does.
  // A product whose passes are all handed out, but not all folded, holds up
  // no request. The render node's devices move on to the next product. They
  // come back to it if passes of it return. A run asked to stop answers no
  // request from the moment it is asked.
  void Serve(Member& member);

  // Tells `member` of each ended product of the frame that it was not told
  // of. This happens when `member` joined after the end went to every
  // render node.
  void TellEnded(Member& member);

  // Hands `member` a block of the oldest product with passes to hand out.
  // Gives that product frame's state, or null when no product has passes.
  ProductFrameState* UMBRA_NULLABLE HandBlock(Member& member);

  // Tells `member` that `product_frame`'s product frame has no pass left. The
  // message is an empty block of the product. It ends the render node's
  // feed of that product.
  void SendEnd(Member& member, const ProductFrameState& product_frame);

  // The number of passes `member` renders in one film interval T at its
  // rate on `product_frame`'s product:
  //
  //   passes = max(1, ⌊r · T⌋)
  //
  // with r the rate in passes per second and T in seconds. A render node of
  // 8 passes/s with T = 4 s gets blocks of 32 passes. Without a rate, the
  // block holds one pass per device that fits the frame, as the render
  // node's kCommitted says. Before kCommitted, it holds one pass per device.
  // The ledger cuts the block to the passes left.
  [[nodiscard]] base::quantity::PassCount BlockSize(
      const Member& member, const ProductFrameState& product_frame) const;

  // Sends `member` the block `passes` of `product_frame`'s product frame, with
  // the render node's T. The frame's measures of `member` count that T. The
  // first block of the product frame starts the measure of the render
  // node's rate.
  void Hand(Member& member, ProductFrameState& product_frame,
            contract::film::PassBatch passes);

  // Ends `product_frame`'s product frame, every pass of which is folded, so no
  // pass can come back. The coordinator node sends every render node an empty
  // block of the product, which ends that product alone. Then it serves the
  // requests that waited. A render node that has not committed the frame yet
  // may drop that block, since its feeds have not begun. Serve tells it again
  // when it asks.
  void End(ProductFrameState& product_frame);

  // The state of the product frame `product`. Fails when `product` is not
  // of this frame.
  [[nodiscard]] std::expected<ProductFrameState*, Fault> ProductFrameOf(
      network::protocol::ProductFrame product) const;

  // Handles `member`'s film of `product`, which is ready, and whose product
  // film is started. Grants the film now, or once the films before it have
  // folded.
  void Ready(Member& member, network::protocol::ProductFrame product);

  // Lets `member` send its film of `product` (kFilmSend). The film's cost
  // is timed from now.
  void Grant(Member& member, network::protocol::ProductFrame product);

  // Grants the next film of `product_frame`'s product, if one waits and none is
  // granted.
  void GrantNext(const ProductFrameState& product_frame);

  // Handles a film of `product` from `member`, which has folded whole into
  // `into`. The product film held `before` passes before this film. In
  // order:
  // 1. The ledger takes the film's passes from `member`: they are folded.
  // 2. The coordinator node measures the render node's rate and the film's
  //    cost.
  // 3. It counts the film into the progress and the display.
  // 4. It grants the next film of the product, if one waits.
  // 5. It ends the product frame once every pass of it is folded.
  void Folded(Member& member, ProductFrameState& into,
              network::protocol::ProductFrame product,
              base::quantity::PassCount before);

  // Shows `product_frame`'s progress line, and its film on the display, if any,
  // with the passes folded so far.
  void StartShowing(const ProductFrameState& product_frame);

  // A film ready whose product film the write of the frame before still
  // held: the render node that sent it, by its id, and its product frame.
  struct WaitingFilm {
    base::identity::RenderNodeId sender = base::identity::kNoRenderNode;
    network::protocol::ProductFrame product;
  };

  base::quantity::FrameIndex frame_;
  Members* members_;
  std::vector<std::unique_ptr<ProductFrameState>>* product_frames_;
  std::vector<contract::film::ProductFilm>* product_films_;
  const FilmRelease* previous_;
  Pace* pace_;
  // What asks the run to stop. Null when nothing does.
  checkpoint::RunControl* UMBRA_NULLABLE control_;
  image::Display* UMBRA_NULLABLE display_;
  FrameMeasures* measures_;
  // The films ready whose product films the write of the frame before
  // still held, in the order they came.
  std::vector<WaitingFilm> waiting_;
  // The render nodes whose block request waits, by their ids, in the order
  // they asked.
  std::vector<base::identity::RenderNodeId> waiting_requests_;
  // The pairs (render node id, product index) where the render node heard
  // of the product's end after its feeds of the frame had begun.
  std::set<
      std::pair<base::identity::RenderNodeId, base::quantity::ProductIndex>>
      told_ended_;
  // The index of the product frame shown: its progress line, and its film
  // on the display, if any.
  base::quantity::ProductIndex shown_;
  // Whether the line and the film of that product frame are shown yet.
  enum class Turn : std::uint8_t { kWaiting, kShowing };
  Turn turn_ = Turn::kWaiting;
  // The film of that product frame on the display, while it shows. None
  // without a display.
  std::optional<FilmDisplay> shown_film_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
