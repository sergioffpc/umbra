// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The passes of one frame on the coordinator node: from the zone that hands a
// pass out until the film that brings it back is folded.
// include/umbra/coordinator/run/coordinator_node.h explains zones, films and
// losses. This file does the work.
//
// What this file answers, by the message that asks:
//
//   the render node sends      the coordinator node
//   kZoneRequest              hands out a zone, or keeps the request
//   kFilmReady                 grants the film, or lets it wait
//   kFilmHeader, kFilmChunk    folds the film
//   kPassesLost                takes back the passes that a GPU lost
//   kHeartbeat                 counts the finished passes in the progress
//
// What waits, and for what:
//
// - A zone request waits when the frame has no pass to hand out. It is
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
#include "umbra/contract/pass/share_by_rate.h"
#include "umbra/contract/pass/zone_feed.h"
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
  // - `pace` sizes the zones;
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

  // Whether `member` waits for its turn to send a film: it has one ready, and
  // holds the grant of none. Then the wait is the coordinator node's doing,
  // which takes one film of a product at a time, and not the render node's.
  [[nodiscard]] bool IsWaitingForItsTurn(const Member& member) const;

  // Takes back every pass that `member` holds, since it is gone. Also:
  // - drops the film that it was sending, and grants the next one that waits;
  // - takes its finished passes that are in no film folded off the progress;
  // - forgets its films and its request that waited.
  // Returns the passes of the image taken back, which may hold a part of a
  // pass (ProductFrameState::ImagePassesOf).
  [[nodiscard]] double ReturnHeld(const Member& member);

  // Handles kPassesLost: a GPU of `member` failed, and lost passes. Those that
  // `member` holds come back, and go to the requests that wait. Those that the
  // GPU had finished come off the progress. Passes of another frame are
  // ignored. Returns the passes of the image taken back, as ReturnHeld does.
  // Fails when the message
  // does not decode, or names a pass of the film that is arriving from
  // `member`, which is not lost. It fails too when its passes, added to the
  // film's, are more than their count holds: they are then more than `member`
  // holds.
  [[nodiscard]] std::expected<double, Fault> ReturnLost(
      const Member& member, std::span<const std::byte> payload);

  // Answers the zone request of `member` (Serve). A request for another frame
  // gets no answer. Fails when the request does not decode.
  [[nodiscard]] std::expected<void, Fault> Answer(
      Member& member, std::span<const std::byte> payload);

  // Answers the zone requests that waited, in the order in which they came.
  // One that still gets no zone waits on.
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

  // Forgets the zone requests that wait, as the run starts to suspend.
  void DropWaitingRequests() { waiting_requests_.clear(); }

  // Holds every zone request from now on, until Release: a guided frame's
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
  // the passes of the checkpoint. The frame calls it as a render node first
  // commits the frame, so that the line's time, like the report's, holds none
  // of the wait for the render nodes: their load of the stage, the compile of
  // their programs, their sync. It calls it too once every product is done
  // before any commit. It does nothing for a frame held, whose progress begins
  // at Release, and nothing once the progress has begun.
  void BeginProgress();

 private:
  // Takes up `product_frame`, whose product film has just started, when it goes
  // on from a checkpoint. Shows the film, when it is that product frame's turn
  // on the display. Ends the product when no pass of it is left to render.
  void Resumed(ProductFrameState& product_frame);

  // Answers the films that waited for the write of the frame before. One whose
  // product film is still not free waits on.
  void AnswerWaiting();

  // Answers a zone request of `member`:
  // 1. Tells it which products have ended, if it does not know (TellEnded).
  // 2. Hands it a zone of the first product that has passes to hand out.
  // 3. When no product has any, keeps the request.
  // A product whose passes are all handed out, and not all folded, holds nobody
  // up. The devices go on to the next product, and come back if passes of this
  // one come back. When the run is asked to stop, no request is answered.
  void Serve(Member& member);

  // Tells `member` of each product that has ended without its knowing. That
  // happens when it joined, or began the frame, after the empty zone went out.
  void TellEnded(Member& member);

  // Hands `member` a zone of the first product with passes to hand out.
  // Returns that product frame, or null when there is none.
  ProductFrameState* UMBRA_NULLABLE HandZone(Member& member);

  // Sends `member` an empty zone of `product_frame`'s product, which ends the
  // product on the render node.
  void SendEnd(Member& member, const ProductFrameState& product_frame);

  // The next zone of `product_frame`'s product for `member`, with every pass
  // left of its image tiles, on CPU devices and on GPUs alike. The zone holds
  // the passes of image tiles of ZoneWork, at least one image tile. Empty when
  // no pass is left.
  [[nodiscard]] contract::pass::TakenZone TakeZone(
      const Member& member, ProductFrameState& product_frame);

  // How much work, in passes of image tiles, the next zone of
  // `product_frame`'s product holds for `member`, whose image tiles hold
  // `passes` passes each. It is the lesser of two amounts.
  //
  // The first is the work of one film interval T. The zone keeps the render
  // node busy about T at its rate r, which counts passes of the whole image.
  // So it holds r · T passes of the whole image, as passes of image tiles:
  //
  //   by T = r · T · I
  //
  // with I the image tiles of the image. T is from 1 s to 60 s
  // (include/umbra/coordinator/run/film_interval.h). So no render node holds
  // hours of work while another holds minutes, whatever is left of the
  // product.
  //
  // The second is the render node's share by rate of the passes of image
  // tiles left, among the render nodes that take part in the frame
  // (include/umbra/contract/pass/share_by_rate.h). The devices of a render
  // node size their zones by the same share
  // (include/umbra/contract/pass/zone_size.h). The share shrinks the zones
  // towards the end of the product, where the time of an image tile is the
  // roughest guess: one of sky is fast, and one of foliage slow.
  //
  // The coordinator node hands a zone to every render node that asks while
  // passes are left. A render node whose share is less than one image tile
  // gets one image tile, the last image tile of the product included. The
  // slower render node takes less through its rate alone.
  //
  // Two zones have no limit in time, since nothing measures them. One is the
  // zone of a render node without a rate, which gets the image tiles of the
  // product's first zone (ProductFrameState::first_zone). The other is a zone
  // of one image tile, which nothing splits.
  [[nodiscard]] base::quantity::ImageTilePassTotal ZoneWork(
      const Member& member, const ProductFrameState& product_frame,
      base::quantity::PassCount passes) const;

  // The render nodes other than `member` that render the frame, and their
  // rates on `product`, whose image holds `image` image tiles, as the share
  // by rate takes them. A render node renders the frame once it has committed
  // it with a device that fits (Member::HasFitDevice). One that is still
  // committing, or whose devices all sit the frame out, takes no pass of it,
  // so it has no share.
  [[nodiscard]] contract::pass::OtherTakers OtherTakersOf(
      const Member& member, base::quantity::ProductIndex product,
      base::quantity::ImageTileCount image) const;

  // Sends `member` the zone `taken` of `product_frame`'s product, with the
  // render node's T. The rate of the first film counts from the first zone.
  void Hand(Member& member, ProductFrameState& product_frame,
            const contract::pass::TakenZone& taken);

  // Ends `product_frame`'s product, of which every pass is folded. Sends every
  // render node an empty zone of it, and answers the requests that wait. A
  // render node that has not committed the frame has no feed for the product
  // yet, and may drop the zone. So Serve tells it again when it asks.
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
  // 5. The product ends when every pass of it is folded. Otherwise the
  //    requests that wait are served again: the film may free passes that a
  //    device lost.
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
  // The render nodes whose zone request waits, by their ids, in the order
  // they asked.
  std::vector<base::identity::RenderNodeId> waiting_requests_;
  // Whether the zone requests are held (Hold).
  enum class Held : std::uint8_t { kNo, kYes };
  Held held_ = Held::kNo;
  // Whether the products' progress has begun (BeginProgress). Until then, no
  // product frame has a line.
  enum class Progress : std::uint8_t { kNotBegun, kBegun };
  Progress progress_ = Progress::kNotBegun;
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
