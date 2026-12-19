// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The films that the merge benchmarks fold together, and the roofline they
// are read against.
//
// A film holds the running mean of a render product's samples (GLOSSARY.md).
// Its layout is a count plane, then one float32 plane per render var
// (include/umbra/contract/film/film_layout.h). A render node merges its device
// films into the render buffers of a partial film
// (include/umbra/contract/film/host_film.h). The coordinator node folds the
// partial films into the product film
// (include/umbra/contract/film/product_film.h).
//
// A merge reads every film once. It reads and writes the buffers once per
// film. Each float costs a subtraction and a multiply-add. That is too
// little arithmetic per byte: only the memory's bandwidth bounds a merge.
//
// A merge is thus measured against the fastest copy of the same bytes. The
// copy writes each film, in turn, into the same buffers. std::ranges::copy
// lowers it to memmove. The merge's rate over the copy's rate is the
// merge's share of the roofline. The roofline is the bandwidth limit of the
// roofline model (Williams, Waterman and Patterson, "Roofline: an
// insightful visual performance model for multicore architectures", CACM
// 52(4), 2009). Near 100 %, the merge is as fast as the memory allows. Only
// fewer bytes would make it faster.
//
// The data windows are 16:9, named by height:
//
//   1080p   1920 × 1080
//   4K      3840 × 2160
//   8K      7680 × 4320
//
// A film holds 1 var or 4. The 1 var is the RGBA color that a beauty render
// writes. The 4 vars add the albedo, the depth and the normal that a
// denoiser reads. With the count plane, 4 vars take 12 floats per pixel:
//
//   1 + 4 + 3 + 1 + 3 = 12
//
// An 8K film of 4 vars is 1.59 GB. A case that merges dozens of them does
// not fit every machine. Affordable tells a case whether its buffers fit.

#pragma once

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fixtures {

// The heights of the 16:9 data windows that the cases merge over.
inline constexpr std::uint32_t k1080p = 1080;
inline constexpr std::uint32_t k4K = 2160;
inline constexpr std::uint32_t k8K = 4320;

// The layout of a film over a 16:9 window `height` pixels tall. The film
// holds `vars` vars: 1 is the color, and 4 is the color, albedo, depth and
// normal. Any other count takes the color alone.
[[nodiscard]] contract::film::FilmLayout FilmLayoutOf(std::uint32_t height,
                                                      std::uint32_t vars);

// The render buffers of the vars over `buffer`, one var per plane of
// `layout`. Each var views its plane's floats in `buffer`. The count plane
// comes first in `buffer`. The result is what the render pass hands
// TakeFilms. `buffer` holds layout.floats floats.
[[nodiscard]] std::vector<contract::product::FilmVar> FilmVarsOver(
    const contract::film::FilmLayout& layout,
    std::span<float> buffer UMBRA_LIFETIMEBOUND);

// Whether `bytes` of buffers fit in half the memory that the machine has
// available now. The other half stays for the system and whatever else
// runs. Affordable returns true when it cannot read the available memory.
[[nodiscard]] bool Affordable(base::quantity::Bytes bytes);

// The rate of a plain copy of each of `films`, in turn, into `into`. The
// rate is in bytes of `films` read per second. `into` is as large as each
// film, and the copy overwrites it. The rate is the median of at least
// three runs, and of as many as fit in 0.2 s.
[[nodiscard]] double CopyRate(std::span<const std::span<const float>> films,
                              std::span<float> into);

// Reports the rates of a merge that reads `bytes` of films per iteration.
// Its timed loop took `loop` of real time. The counters are:
// - "bytes_per_second";
// - "roofline": the merge's rate as a percentage of `copy_rate`, the
//   CopyRate over the same buffers.
void ReportMergeRates(benchmark::State& state, base::quantity::Bytes bytes,
                      std::chrono::duration<double> loop, double copy_rate);

}  // namespace umbra::fixtures

UMBRA_ASSUME_NONNULL_END
