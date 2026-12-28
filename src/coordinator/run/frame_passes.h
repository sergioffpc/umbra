// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The passes of one frame on the coordinator node: from the block that hands a
// pass out until the film that brings it back is folded.
// include/umbra/coordinator/run/coordinator_node.h explains blocks, films and
// losses. This file does the work.
//
// What this file answers, by the message that asks:
//
//   the render node sends      the coordinator node
//   kBlockRequest              hands out a block, or keeps the request
//   kFilmReady                 grants the film, or lets it wait
//   kFilmHeader, kFilmChunk    folds the film
//   kPassesLost                takes back the passes that a GPU lost
//   kHeartbeat                 counts the finished passes in the progress
//
// What waits, and for what:
//
// - A block request waits when the frame has no pass to hand out. It is
//   answered when passes come back. If none do, the request is dropped with the
//   frame, and the render node asks anew in the next one.
// - A film waits in two cases. Another film of the product may be arriving,
//   since one arrives at a time (include/umbra/contract/film/product_film.h).
//   Or the write of the frame before still reads from the product film
//   (frame_write.h).
//
// A render node that is gone waits for nothing. Its passes come back, its film
// that was arriving is dropped, and its requests are forgotten.
//
// A message that makes no sense is a fault: it does not decode, or names a pass
// that the render node does not hold. The functions below return it, and
// frame_run.h then loses the render node, and not the run. frame_measures.h
// measures the render nodes as their films fold.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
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
#include "umbra/contract/pass/blocks.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// What was wrong with a message of an accepted render node. It becomes the
// reason for which the render node is lost.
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

  // Starts each product whose product film is free of the write of the frame
  // before. Then answers the films that waited for it. Fails with kInternal
  // when no product film was reserved for a product, or when the frame is
  // larger than what was reserved.
  [[nodiscard]] std::expected<void, base::core::Error> StartFree();

  // Takes back every pass that `member` holds, since it is gone. Also:
  // - drops the film that it was sending, and grants the next one that waits;
  // - takes its finished passes that are in no film folded off the progress;
  // - forgets its films and its request that waited.
  // Returns the number of passes taken back.
  [[nodiscard]] base::quantity::PassTotal ReturnHeld(const Member& member);

  // Handles kPassesLost: a GPU of `member` failed, and lost passes. Those that
  // `member` holds come back, and go to the requests that wait. Those that the
  // GPU had finished come off the progress. Passes of another frame are
  // ignored. Returns the number of passes taken back. Fails when the message
  // does not decode, or names a pass of the film that is arriving from
  // `member`, which is not lost.
  [[nodiscard]] std::expected<base::quantity::PassTotal, Fault> ReturnLost(
      const Member& member, std::span<const std::byte> payload);

  // Answers the block request of `member` (Serve). A request for another frame
  // gets no answer. Fails when the request does not decode.
  [[nodiscard]] std::expected<void, Fault> Answer(
      Member& member, std::span<const std::byte> payload);

  // Answers the block requests that waited, in the order in which they came.
  // One that still gets no block waits on.
  void AnswerWaitingRequests();

  // Handles kFilmReady: `member` has a film to send. Grants it, or lets it
  // wait, as the file's description says. Fails when the message does not
  // decode, or names no product of this frame.
  [[nodiscard]] std::expected<void, Fault> Authorize(
      Member& member, std::span<const std::byte> payload);

  // Handles kFilmHeader: a film of `member` starts to arrive. Fails when the
  // header does not decode, when the film was not granted, when it names a pass
  // that `member` does not hold, or when it does not fit its product.
  [[nodiscard]] std::expected<void, Fault> Begin(
      const Member& member, std::span<const std::byte> payload);

  // Handles kFilmChunk: folds the next piece of the film of `member`. After the
  // last piece, the film is folded whole (Folded). Fails when the chunk does
  // not decode, when no film of `member` is arriving, or when the chunk goes
  // past the end of the film.
  [[nodiscard]] std::expected<void, Fault> Take(
      Member& member, std::span<const std::byte> payload);

  // Handles kHeartbeat: counts the passes that `member` has finished into the
  // progress, and measures which of its devices run slowed down. A heartbeat
  // about another frame counts for neither. The live figures of the devices go
  // on the process's board in any case, for the progress's device lines
  // (include/umbra/base/machine/live_devices.h). Fails when the heartbeat does
  // not decode.
  [[nodiscard]] std::expected<void, Fault> Hear(
      const Member& member, std::span<const std::byte> payload);

  // Moves the display and the progress line on to the first product frame that
  // is not whole. Ends the line of each whole one before it.
  void Advance();

  // Shows `pixels`, the small image of the learning phase through the camera
  // of product `product`, on the display, if there is one: in every product
  // frame of that camera, as its turn comes, until its own pixels replace it
  // (src/coordinator/run/film_display.h). The product frame shown takes it at
  // once, even while the frame's passes are held. Fails when `product` is
  // not of this frame, or when `pixels` does not cover the small image's
  // data window.
  [[nodiscard]] std::expected<void, Fault> ShowSmallImage(
      base::quantity::ProductIndex product, std::vector<float> pixels);

  // Whether the run has been asked to stop: to suspend, or to cancel.
  [[nodiscard]] bool IsStopping() const;

  // Forgets the block requests that wait, as the run starts to suspend.
  void DropWaitingRequests() { waiting_requests_.clear(); }

  // Holds every block request from now on, until Release: a guided frame's
  // passes go out only once the render nodes have the field to render with
  // (include/umbra/contract/pass/learning.h).
  // The products' progress lines wait meanwhile, so that their times leave
  // out the learning phase.
  void Hold() { held_ = Held::kYes; }
  // Begins the products' progress (BeginProgress), and answers the requests
  // held, and those that come from now on.
  void Release();

  // Gives each product frame its line "Rendering <file>", and the progress
  // that counts into it. A product that goes on from a checkpoint starts with
  // the passes of the checkpoint. The frame calls it once, as its passes may
  // first go out: at once, or at Release for a frame held.
  void BeginProgress();

 private:
  // Takes up `product_frame`, whose product film has just started, when it goes
  // on from a checkpoint. Shows the film, when it is that product frame's turn
  // on the display. Ends the product when no pass of it is left to render.
  void Resumed(ProductFrameState& product_frame);

  // Answers the films that waited for the write of the frame before. One whose
  // product film is still not free waits on.
  void AnswerWaiting();

  // Answers a block request of `member`:
  // 1. Tells it which products have ended, if it does not know (TellEnded).
  // 2. Hands it a block of the first product that has passes to hand out.
  // 3. When no product has any, keeps the request.
  // A product whose passes are all handed out, and not all folded, holds nobody
  // up. The devices go on to the next product, and come back if passes of this
  // one come back. When the run is asked to stop, no request is answered.
  void Serve(Member& member);

  // Tells `member` of each product that has ended without its knowing. That
  // happens when it joined, or began the frame, after the empty block went out.
  void TellEnded(Member& member);

  // Hands `member` a block of the first product with passes to hand out.
  // Returns that product frame, or null when there is none.
  ProductFrameState* UMBRA_NULLABLE HandBlock(Member& member);

  // Sends `member` an empty block of `product_frame`'s product, which ends the
  // product on the render node.
  void SendEnd(Member& member, const ProductFrameState& product_frame);

  // The next zone of `product_frame`'s product for `member`, in a run on CPU
  // devices, with every pass left of its image tiles (ProductFrameState::
  // Blocks). The zone holds the passes of image tiles of ZoneWork, at least one
  // image tile. Empty when no pass is left, or when ZoneWork gives none.
  [[nodiscard]] contract::pass::Block TakeZone(
      const Member& member, ProductFrameState& product_frame);

  // How much work, in passes of image tiles, the next zone of
  // `product_frame`'s product holds for `member`, whose image tiles hold
  // `passes` passes each. The zone keeps the render node busy about one film
  // interval T at its rate r, which counts passes of the whole image. So it
  // holds r · T passes of the whole image, as passes of image tiles:
  //
  //   by T = r · T · I
  //
  // with I the image tiles of the image. While other render nodes R take part
  // in the frame, the zone is also at most half of the render node's share of
  // the passes of image tiles left, L:
  //
  //   share = L · r / (2 · (r + R))
  //
  // R adds up the other render nodes' rates. Until each of them has a rate,
  // the share is L / (2 · N), with N the render nodes. The share shrinks the
  // zones towards the end of the product, where the time of an image tile is
  // the roughest guess: one of sky is fast, and one of foliage slow. Halving
  // the share, as factoring does (src/contract/pass/batch_size.h), leaves a
  // render node that guessed too low the time to catch up.
  //
  // A render node whose share is less than one image tile gets none, unless
  // it is the fastest: the faster ones render the last image tiles. Its
  // request waits, and ZoneWork gives nothing. A render node without a rate
  // gets kCpuZoneImageTiles image tiles.
  [[nodiscard]] std::optional<base::quantity::ImageTilePassTotal> ZoneWork(
      const Member& member, const ProductFrameState& product_frame,
      base::quantity::PassCount passes) const;

  // The render nodes other than `member` that render the frame, and their
  // rates on `product`, in passes of the whole image per second.
  struct OtherRates {
    // The render nodes, and those of them with a rate.
    base::quantity::RenderNodeCount count;
    base::quantity::RenderNodeCount rated;
    // Their rates added up, and the largest.
    double together = 0.0;
    double fastest = 0.0;
  };
  [[nodiscard]] OtherRates OtherRatesOf(
      const Member& member, base::quantity::ProductIndex product) const;

  // How many passes a block of `product_frame`'s product holds for `member`,
  // in a run on GPUs: as many as the render node renders in one film interval
  // T at its rate r, which counts passes of the whole image. A block is of one
  // zone, a part of the image, so its passes make that work when there are z
  // zones in the image:
  //
  //   passes = max(1, ⌊⌊r · T⌋ · z⌋)
  //
  // ⌊ ⌋ rounds down, and z is the image's image tiles over a zone's. For
  // example, 8 passes per second with T = 4 s give 32 passes of the image. In
  // an image of 2 zones, that is 64 passes of a zone. Without a rate, the
  // block holds the work of one pass of the image for each device with room
  // for the frame, or for each device when the render node has not committed
  // the frame. The ledger gives fewer when fewer are left.
  [[nodiscard]] base::quantity::PassCount BlockSize(
      const Member& member, const ProductFrameState& product_frame) const;

  // Sends `member` the block `block` of `product_frame`'s product, with the
  // render node's T. The rate of the first film counts from the first block.
  void Hand(Member& member, ProductFrameState& product_frame,
            const contract::pass::Block& block);

  // Ends `product_frame`'s product, of which every pass is folded. Sends every
  // render node an empty block of it, and answers the requests that wait. A
  // render node that has not committed the frame has no feed for the product
  // yet, and may drop the block. So Serve tells it again when it asks.
  void End(ProductFrameState& product_frame);

  // The state of the product frame `product`. Fails when `product` is not
  // of this frame.
  [[nodiscard]] std::expected<ProductFrameState*, Fault> ProductFrameOf(
      network::protocol::ProductFrame product) const;

  // Grants the film of `product` that `member` has ready, or lets it wait
  // behind the films before it. The product film is free.
  void Ready(Member& member, network::protocol::ProductFrame product);

  // Lets `member` send its film of `product` (kFilmSend). The cost of the film
  // counts from now.
  void Grant(Member& member, network::protocol::ProductFrame product);

  // Grants the next film of `product_frame`'s product, if one waits and none is
  // granted.
  void GrantNext(const ProductFrameState& product_frame);

  // Handles a film of `product` from `member` that has folded whole into
  // `into`. The product film held `before` passes before it:
  // 1. The ledger notes that the passes are folded, and `member` no longer
  //    holds them.
  // 2. The rate of `member` and the cost of the film are measured.
  // 3. The progress and the display move on.
  // 4. The next film that waits is granted.
  // 5. The product ends when every pass of it is folded.
  void Folded(Member& member, ProductFrameState& into,
              network::protocol::ProductFrame product);

  // Shows the progress line of `product_frame`, and its image on the display,
  // if there is one.
  void StartShowing(const ProductFrameState& product_frame);

  // Begins the display of `product_frame`, with the small image of its
  // camera, if one has come, and returns it. There is a display.
  FilmDisplay& OpenDisplay(const ProductFrameState& product_frame);

  // The current buffer of `product_frame`'s product film, or nothing before
  // any pass of it has folded.
  [[nodiscard]] static std::span<const float> FoldedFilmOf(
      const ProductFrameState& product_frame);

  // A film that waits for the write of the frame before: the render node that
  // has it, and its product frame.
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
  // The films that wait for the write of the frame before, in the order in
  // which they came.
  std::vector<WaitingFilm> waiting_;
  // The render nodes whose block request waits, by their ids, in the order
  // they asked.
  std::vector<base::identity::RenderNodeId> waiting_requests_;
  // Whether the block requests are held (Hold).
  enum class Held : std::uint8_t { kNo, kYes };
  Held held_ = Held::kNo;
  // Which render nodes know of which products' ends, as pairs of the render
  // node's number and the product's index. A render node counts only when it
  // had committed the frame as it was told.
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
  // The small image of the learning phase through each camera prim, by the
  // prim's path, for the product frames that show later.
  std::map<std::string, SmallImage, std::less<>> small_images_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
