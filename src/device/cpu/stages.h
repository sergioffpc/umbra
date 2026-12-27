// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How one thread of a CPU device renders one image tile, a small square of the
// image. The thread carries the image tile's paths together through the
// wavefront stages, in a buffer of its own. src/device/cpu/paths.h explains the
// stages and the buffer. All of it is on the hot path, and neither allocates
// nor locks (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <span>

#include "learning.h"
#include "paths.h"
#include "render.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/film_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Renders every pass of the batch that `state` holds, over every pixel of
// `image_tile`, a part of the product's data window. Takes the mean of each
// pixel's samples into `film`, the planes of `state`'s device film. `paths` is
// the calling thread's own path buffer. What it held before does not matter.
// In a learning render, `records` is the thread's own buffer of bounce
// records, and each path's light samples go to the render's output
// (src/device/cpu/learning.h). It is null otherwise.
void RenderImageTile(const RenderState& state, PathBuffer& paths,
                     BounceRecords* UMBRA_NULLABLE records,
                     const contract::product::PixelWindow& image_tile,
                     std::span<float> film) [[clang::nonblocking]];

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
