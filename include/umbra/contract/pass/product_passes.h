// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where a render node gets the image tiles of a frame's render products, and
// where it sends what it renders. A pass is one sample of every pixel, and an
// image tile a square of pixels (include/umbra/contract/product/image_tiles.h).
// This file owns the partial film.
//
// The problem. A render node renders only some image tiles of a product, and
// other render nodes render the rest. The coordinator node makes the image from
// all of them. So it needs the render node's results, and more than once: the
// user wants to see the image grow, and a render node that is lost takes with
// it all that it has not sent. Inside the render node, the results lie in
// several films, one per device.
//
// The solution. Every so often, the render node merges its devices' films into
// one, and sends that: a partial film. The film holds, for each pixel, the mean
// of the samples and how many there are. It also says how many passes they
// are, in each zone of image tiles:
//
//   cpu1's film   image tiles 0–63, 8 passes   ─┐
//                                               ├─ merge ─▶ partial film
//   cpu0's film   image tiles 64–79, 64 passes ─┘
//
//   partial film  image tiles 0–63, 8 passes; 64–79, 64 passes
//
// One partial film, step by step:
//
// 1. A partial film is due. Every device hands its film over once it has
//    rendered the step it is on, and starts a new one at zero passes: swap and
//    zero (include/umbra/contract/film/host_film.h).
// 2. The render node merges the films that were handed over. Each pixel's mean
//    is weighted by its number of samples, so 9 samples of one device count
//    three times as much as 3 of another. The merge then empties those films.
//    So each pass is in exactly one partial film.
// 3. The render node sends the partial film, as the film of its zones: the
//    pixels of the image tiles 0 to 79 above, and no other
//    (include/umbra/contract/film/zone_pixels.h). The coordinator node folds it
//    into the product film (include/umbra/contract/film/product_film.h). When
//    every pass is there, the coordinator node denoises the image and writes
//    it.
//
// The image tiles come the other way, in zones. Each product has a feed that
// holds them (include/umbra/contract/pass/zone_feed.h), and the devices take
// their zones from it. ProductPasses is the interface between the two sides:
// the render asks it for feeds and gives it films, and the network's side
// implements it (src/network/service/frame_feeds.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/frame_parameters.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// What sends a partial film. It gets the film's buffers, its passes in each
// zone and the product's image tiles, all valid during the call only. The
// buffers hold each pixel's count of samples, and one plane per render var in
// the layout's order. A plane holds each pixel's mean over those passes. The
// buffers cover the whole data window, and only the pixels of the zones of
// `passes` hold samples. The image tiles say which pixels those are, so the
// sink sends them alone (include/umbra/contract/film/zone_pixels.h).
using FilmSink = std::function<void(const film::FilmBuffers& film,
                                    const film::ZonePasses& passes,
                                    const film::FilmImageTiles& tiles)>;

// The partial films of one render product on a render node, made from one
// HostFilm per device:
// - Ask has every device hand its film over after the step it renders.
// - Take merges what the devices have handed over since the last Take. It
//   merges into the render buffers of the product's vars, and into a count
//   plane of its own. Then it empties the films.
//
// PartialFilms is thread-safe. Two takes never run at once, and a device may
// hand over while a take merges. HandedOver waits for neither.
class PartialFilms {
 public:
  // The partial films of the devices' `films`, laid out as `layout` over the
  // window of `tiles`, the product's image tiles. They merge into the buffers
  // of `vars`, in the layout's order. PartialFilms asks for the hand-overs
  // through `requests`, which the devices' frame parameters answer. All five
  // outlive it. The layout and the image tiles are read only from the first
  // take on.
  PartialFilms(std::span<film::HostFilm> films UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const film::FilmLayout& layout UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const film::FilmImageTiles& tiles UMBRA_LIFETIME_CAPTURE_BY_THIS,
               std::span<const product::FilmVar> vars
                   UMBRA_LIFETIME_CAPTURE_BY_THIS,
               product::CopyRequest& requests UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : films_(films),
        layout_(&layout),
        tiles_(&tiles),
        vars_(vars),
        requests_(&requests) {}

  // Asks every device to hand its film over after the step it renders.
  void Ask() { requests_->Raise(); }

  // Merges the films handed over since the last take into the vars'
  // buffers and the counts, and empties the films. When the partial film
  // holds a pass, `send` sends it before the next take may write the
  // buffers. Returns the passes the partial film holds: 0 when no device has
  // handed a pass over since the last take. The first take allocates the
  // counts, off the hot path.
  base::quantity::ImageTilePassTotal Take(const FilmSink& send)
      UMBRA_EXCLUDES(mutex_);

  // The passes that the devices have handed over since the last take. The next
  // take sends these, and any handed over meanwhile. It takes no lock, so it
  // never waits for a hand-over or a take. A hand-over or a take that has ended
  // counts. For one still in progress on another thread, it gives that film's
  // passes from before.
  [[nodiscard]] base::quantity::ImageTilePassTotal HandedOver() const;

 private:
  // The device films, one per device. See the constructor.
  std::span<film::HostFilm> films_;
  // The layout of every film. See the constructor.
  const film::FilmLayout* layout_;
  // The product's image tiles. See the constructor.
  const film::FilmImageTiles* tiles_;
  // The vars whose render buffers a take merges into. See the constructor.
  std::span<const product::FilmVar> vars_;
  // What Ask raises for the devices to answer. See the constructor.
  product::CopyRequest* requests_;
  // Held while a take merges and sends. So it comes before the locks of the
  // device films (include/umbra/contract/film/host_film.h), and before those
  // that the take's `send` takes: on a render node, the outbox's
  // (include/umbra/network/service/outbox.h) and the connection's
  // (include/umbra/network/transport/connection.h).
  std::mutex mutex_;
  // The partial film's count plane: one float per pixel of the layout,
  // which no render buffer holds.
  std::vector<float> counts_ UMBRA_GUARDED_BY(mutex_);
};

// Where the products of a frame get their passes and send their films, when
// another process hands the passes out. The render's host threads call its
// methods, outside the hot path.
class ProductPasses {
 public:
  ProductPasses() = default;
  ProductPasses(const ProductPasses&) = delete;
  ProductPasses& operator=(const ProductPasses&) = delete;
  ProductPasses(ProductPasses&&) = delete;
  ProductPasses& operator=(ProductPasses&&) = delete;
  virtual ~ProductPasses() = default;

  // The feed from which the devices take the passes of `product`, a product
  // of the frame being prepared. The feed outlives the product's render. It is
  // null when whoever hands the passes out knows no such product of the frame.
  // The render then fails.
  [[nodiscard]] virtual PassFeed* UMBRA_NULLABLE
  FeedOf(base::quantity::ProductIndex product) = 0;

  // Called as `product` is prepared, before any device renders it. The devices
  // will hand their films over to `films`, which lives until Finished returns.
  // Returns what tells the devices when a partial film is due. The returned
  // FilmSchedule outlives the render.
  [[nodiscard]] virtual product::FilmSchedule& Rendering(
      base::quantity::ProductIndex product, PartialFilms& films) = 0;

  // Called once no device renders `product` any more. What the devices handed
  // over since the last partial film is the product's last, and Finished sends
  // it from the PartialFilms given to Rendering. Once Finished returns, nothing
  // uses those PartialFilms or a film being sent, so the caller may free them.
  // It is called once per product that Rendering was called for, on the thread
  // that finishes the frame.
  virtual void Finished(base::quantity::ProductIndex product) = 0;

  // What the devices ask in the learning phase of the frame being prepared
  // (include/umbra/contract/pass/learning.h), before they render any of its
  // products. It outlives the frame's render. Null when whoever hands the
  // passes out guides no frame: the devices then render at once, with no
  // field. Null by default.
  [[nodiscard]] virtual FrameGuidance* UMBRA_NULLABLE Guidance() {
    return nullptr;
  }
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
