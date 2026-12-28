// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders the blocks of a product: each image tile through all
// the passes of its block, then the next image tile
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md).
//
// The problem. A thread that renders a batch of passes over the whole image
// reads, for each image tile, the BVHs and the textures of what the image tile
// sees. With many batches, the thread reads them once per batch, and in a large
// scene they no longer lie in its caches. And the threads wait for one another
// at the end of each batch.
//
// The solution. The device takes blocks: a zone, a run of consecutive image
// tiles, and the passes each of them renders
// (include/umbra/contract/pass/zone_feed.h). Each thread takes the next image
// tile of the blocks the device holds, and renders it from its first pass to
// its last. Then it takes the next one. A thread never waits for another while
// there is an image tile to take.
//
// Steps. A thread renders an image tile in steps of kStepPasses passes
// (include/umbra/contract/pass/pass_feed.h). A step ends at a multiple of
// kStepPasses, or at the image tile's last pass. Between two steps, the thread
// looks at what the device has to do besides:
//
// - When the host asked for a copy of the film, the thread pauses. The last
//   thread to pause hands the film over, with the passes each image tile holds.
//   Then every thread goes on.
// - When the run stops, the thread gives its image tile back: the film holds
//   the passes it rendered, and the others are not rendered.
//
// So a thread waits at most one step before the film goes.
//
//   thread 0  │ tile 0: 0–15 │ 16–31 │ 32–47 │ tile 4: 0–15 │ ...
//   thread 1  │ tile 1: 0–15 │ 16–31 │ 32–47 │ tile 5: 0–15 │ ...
//                                    ↑ copy asked: both pause here
//
// Zone sizes. The device takes zones of the blocks it holds, as many image
// tiles at a time as contract::pass::ZoneSize says. Its first zone of a run
// holds an image tile for each thread. From then on, the device knows its time
// per pass of an image tile, which its steps measure, and takes a zone of the
// image tiles it renders in its share of the time that the work left takes the
// devices together: a device twice as fast as the others takes twice as many.
// Near the end, a zone is no larger than the device can render before the
// faster devices end the rest, and a device that cannot end even one image tile
// in time steps aside, as
// docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md
// says. A device alone takes every image tile at hand.
//
// Splits. At the end of a product, threads run out of image tiles while others
// still render theirs, maybe through many passes. A thread that ends a step,
// with passes left of its image tile, splits the image tile when a thread is
// idle and no image tile is left to take. The image tile's next steps are then
// rendered by parts of kPartSize × kPartSize pixels, a part per thread, and the
// threads end the image tile together (src/device/cpu/split_image_tiles.cc).
//
// What the film holds. Each image tile's pixels hold the mean of the passes
// the thread rendered of it since the film last went to the host. The film
// goes with those passes, image tile by image tile
// (contract::film::ZonePasses). Once it went by swap and zero, each pixel's
// count is 0, and the next step of an image tile restarts its mean.

#pragma once

#include <cstdint>
#include <expected>

#include "render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The side of a part of a split image tile, in pixels. At the end of a
// product, a thread with no image tile left helps another to finish its image
// tile: the image tile is split into parts of kPartSize × kPartSize pixels,
// and each thread renders a part through the image tile's step. The split is
// by pixels, and never by passes, so a pixel's passes stay in order. An image
// tile of 16 × 16 pixels has 4 parts. A part still holds 1,024 paths per
// step of 16 passes.
inline constexpr std::int32_t kPartSize = 8;

// How many parts an image tile of the pixels of `image_tile` splits into:
// those of kPartSize a side, the last column and row of them cut at its edge.
[[nodiscard]] base::quantity::ImageTileCount SplitParts(
    const contract::product::PixelWindow& image_tile);

// The pixels of part number `part` of `image_tile`, counted row by row from
// its top left. `part` is less than SplitParts.
[[nodiscard]] contract::product::PixelWindow SplitPart(
    const contract::product::PixelWindow& image_tile,
    base::quantity::ImageTileCount part);

// Renders the blocks it takes from `passes`' counter into the device film of
// `state`, as the file description says, until the counter has no block left
// or stops. It runs on the device's arena, after StartProduct has readied
// `state` for `frame`. The device's image tiles are numbered as the zones of
// the blocks number them: of kImageTileSize, on a render node.
// - It gives the film to `host` when contract::film::FilmHandOff says so.
// - It records the product's render in `passes`' log as one batch.
//
// Fails when the film fails to go. The passes that the device took and that
// `host` does not hold are then lost, and it tells the counter which they are
// (ImageTileCounter::Lose).
[[nodiscard]] std::expected<void, base::core::Error> RenderZones(
    RenderState& state, const contract::product::FrameParameters& frame,
    const BatchSource& passes, contract::film::HostFilm& host);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
