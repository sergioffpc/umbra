// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How one thread of a CPU device renders one tile. The render runs on the
// hot path, without allocating or locking
// (docs/adr/0003-no-allocations-on-the-hot-path.md). The thread carries the
// tile's paths through the wavefront stages of src/device/cpu/paths.h, in
// its own path buffer.

#pragma once

#include <span>

#include "paths.h"
#include "render.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/film_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Renders every pass of the batch that `state` holds, over every pixel of
// `tile`, a part of the product's data window. Takes the mean of each
// pixel's samples into `film`, the planes of `state`'s device film. `paths`
// is the calling thread's own path buffer. What it held before does not
// matter.
void RenderTile(const RenderState& state, PathBuffer& paths,
                const contract::product::PixelWindow& tile,
                std::span<float> film) [[clang::nonblocking]];

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
