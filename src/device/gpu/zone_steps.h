// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU device's host thread renders the blocks of a product: each zone
// through all the passes of its block, in steps, then the next zone
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md).
//
// The problem. A GPU renders many paths at once, about a million
// (src/device/gpu/backend/paths.h). A CPU thread renders an image tile through
// all its passes, but an image tile of 16 × 16 pixels is 256 paths a pass: far
// too few to fill a GPU. Yet both kinds of device have to take their work in
// the same way, as zones, so that the holder of a zone renders all of its
// passes in order, and can later decide where each part of it stops.
//
// The solution. A GPU takes larger zones, of 256 image tiles
// (contract::product::kGpuZoneImageTiles), and renders all the pixels of its
// zone at once. It goes through the passes in steps of 16
// (contract::pass::kStepPasses). One step of a whole zone is 16 passes of
// 65,536 pixels, which fills one wave of paths:
//
//   zone 0:  │ passes 0–15 │ 16–31 │ 32–47 │      zone 1:  │ 0–15 │ ...
//                           ↑ copy asked: the film goes here
//
// The host thread queues a step and waits for it. Between two steps it looks
// at what the device has to do besides, as a CPU thread does:
//
// - When the host asked for a copy of the film, the film goes, with the passes
//   each image tile holds. When it went by swap and zero, the GPU sets its film
//   to zero.
// - When the run stops, the GPU renders no step more. The film holds the
//   passes it rendered, and the others are not rendered.
//
// A GPU that fails in the middle of a zone gives back every pass of the zone
// that no copy of its film holds. On a render node, the coordinator node hands
// them out again, to another GPU (contract::pass::ImageTileCounter::Lose).

#pragma once

#include <expected>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/gpu/module_abi.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::internal {

// What the host thread asks of a GPU while it renders a product, once the
// product is prepared: the module's calls. Each call waits for its work.
class GpuSteps {
 public:
  GpuSteps() = default;
  GpuSteps(const GpuSteps&) = delete;
  GpuSteps& operator=(const GpuSteps&) = delete;
  GpuSteps(GpuSteps&&) = delete;
  GpuSteps& operator=(GpuSteps&&) = delete;
  virtual ~GpuSteps() = default;

  // Renders the passes of `step` of every pixel of its zone into the device
  // film. Each pixel's samples join the mean that its count says it holds.
  // Gives the samples it dropped as not finite, and the rays it traced.
  [[nodiscard]] virtual std::expected<RenderedStep, base::core::Error>
  RenderStep(const contract::pass::TakenZone& step) = 0;

  // Copies the device film into `film`, in host memory.
  [[nodiscard]] virtual std::expected<void, base::core::Error> CopyFilm(
      std::span<float> film) = 0;

  // Sets every float of the device film to 0: each pixel holds no sample.
  [[nodiscard]] virtual std::expected<void, base::core::Error> ClearFilm() = 0;
};

// Renders the blocks that `gpu` takes from `passes`, as the file description
// says, until the counter has no block left or stops. `frame` is the product
// that `gpu` is prepared for, whose film is laid out as
// contract::film::PlanFilm plans it for `frame`. The film
// goes to `film` when contract::film::FilmHandOff says so. The render is
// recorded in `log` as one batch, of the passes of the whole image that the
// device rendered.
//
// Fails when a step or a copy fails. The passes that the device took and that
// `film` does not hold are then lost, and it tells the counter which they are
// (contract::pass::ImageTileCounter::Lose).
[[nodiscard]] std::expected<void, base::core::Error> RenderZones(
    GpuSteps& gpu, const contract::product::FrameParameters& frame,
    contract::pass::ImageTileCounter& passes, contract::film::HostFilm& film,
    contract::pass::BatchLog& log);

}  // namespace umbra::device::gpu::internal

UMBRA_ASSUME_NONNULL_END
