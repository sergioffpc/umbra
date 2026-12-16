// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How one thread of a CPU device renders one tile, on the hot path: without
// allocating or locking (docs/adr/0003-no-allocations-on-the-hot-path.md). It
// carries the tile's paths through the stages of src/device/cpu/paths.h, in the
// thread's own buffer.

#pragma once

#include <span>

#include "paths.h"
#include "render.h"
#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Renders every pass of the batch that `state` holds, over every pixel of
// `tile`, a part of the product's data window. Takes the mean of each pixel's
// samples into `film`, the planes of `state`'s film. `paths` is the calling
// thread's own buffer, and what it held before does not matter.
void RenderTile(const RenderState& state, PathBuffer& paths,
                const device::PixelWindow& tile, std::span<float> film)
    [[clang::nonblocking]];

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
