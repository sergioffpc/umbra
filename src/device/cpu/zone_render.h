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
// (include/umbra/contract/pass/blocks.h). Each thread takes the next image tile
// of the blocks the device holds, and renders it from its first pass to its
// last. Then it takes the next one. A thread never waits for another while
// there is an image tile to take.
//
// Steps. A thread renders an image tile in steps of kStepPasses passes. A step
// ends at a multiple of kStepPasses, or at the image tile's last pass. Between
// two steps, the thread looks at what the device has to do besides:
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
// What the film holds. Each image tile's pixels hold the mean of the passes
// the thread rendered of it since the film last went to the host. The film
// goes with those passes, image tile by image tile
// (contract::film::ZonePasses). Once it went by swap and zero, each pixel's
// count is 0, and the next step of an image tile restarts its mean.

#pragma once

#include <expected>

#include "render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/product/frame_parameters.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The passes a thread renders of an image tile at a time, at most. Each step
// is long enough that the checks between two steps cost nothing next to it,
// and short enough that a copy of the film waits little for it: 16 passes of
// an image tile of 16 × 16 pixels are 4,096 paths.
inline constexpr base::quantity::PassCount kStepPasses(16);

// The end of the step that starts at `pass`, of passes that end at `end`: the
// multiple of kStepPasses after `pass`, or `end` when it comes first.
[[nodiscard]] base::quantity::PassIndex StepEnd(base::quantity::PassIndex pass,
                                                base::quantity::PassIndex end);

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
// (PassCounter::Lose).
[[nodiscard]] std::expected<void, base::core::Error> RenderZones(
    RenderState& state, const contract::product::FrameParameters& frame,
    const BatchSource& passes, contract::film::HostFilm& host);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
