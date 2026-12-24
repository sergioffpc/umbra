// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The films that the merge benchmarks fold together, and the measure that tells
// whether a merge is fast. This file owns the roofline of a merge.
//
// What is merged. A film holds, for each pixel, the mean of its samples so far
// and how many they are. Each device that renders has a film of its own. To get
// the image, umbra merges the films: first those of the devices of one machine,
// then those of the machines. include/umbra/contract/film/film_layout.h
// explains the films and the merge.
//
// The problem. A benchmark says that a merge takes 50 ms. Is that slow? Compare
// it with the fastest thing that can be done to the same bytes.
//
// A merge reads every film once. It copies the first film into the buffers of
// the result. For each further film, it reads the buffers, moves each mean
// toward the film's, and writes the buffers back. Moving a mean takes a few
// arithmetic operations, and a core does them faster than the memory brings the
// numbers. So the memory is what limits a merge.
//
// The roofline. A copy of the same films, one after another into the same
// buffers, does no arithmetic at all. Its rate, in bytes of films per second,
// is about as fast as the memory goes. That is the merge's roofline: a roof
// that no merge can pass by much. The benchmark reports the merge's rate as a
// share of the copy's. For example, let the copy read 20 GB of films per
// second, and the merge 15 GB:
//
//   copy   ████████████████████  20 GB/s  the roofline
//   merge  ███████████████       15 GB/s  75%
//
// Near 100%, better code would not make the merge faster. Only fewer bytes
// would. The idea is that of the roofline model, which draws the same limit for
// any program, from how much arithmetic it does per byte.
//
// The films. The data window, the rectangle of pixels that is rendered, has the
// shape 16:9. Its height names it:
//
//   1080p   1920 × 1080
//   4K      3840 × 2160
//   8K      7680 × 4320
//
// A film holds 1 or 4 render vars, the quantities that each pixel has. With 1,
// it is the color, in 4 numbers: red, green, blue and alpha, which says how
// much of the pixel is covered. With 4, the film adds what a denoiser reads
// (include/umbra/coordinator/image/denoiser.h). Those are the albedo, the share
// of light that a surface sends back; the depth, how far away it is; and the
// normal, the direction that it faces. With the count of samples, 4 vars take
// 12 floats per pixel:
//
//   1 count + 4 color + 3 albedo + 1 depth + 3 normal = 12
//
// An 8K film of 4 vars takes 1.59 GB, and a case may merge dozens of them. That
// does not fit every machine. Affordable tells a case whether its buffers fit.
//
// Sources:
// - Samuel Williams, Andrew Waterman and David Patterson, "Roofline: An
//   Insightful Visual Performance Model for Multicore Architectures",
//   Communications of the ACM 52(4), 2009, doi:10.1145/1498765.1498785; the
//   limit that the memory's bandwidth sets.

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

// The render buffers of the vars over `buffer`, one var per plane of `layout`.
// Each var views the floats of its plane in `buffer`. The plane of the counts
// comes first in `buffer`, and no var views it. A render pass hands such
// buffers to TakeFilms, the merge (include/umbra/contract/film/host_film.h).
// `buffer` holds layout.floats floats.
[[nodiscard]] std::vector<contract::product::FilmVar> FilmVarsOver(
    const contract::film::FilmLayout& layout,
    std::span<float> buffer UMBRA_LIFETIMEBOUND);

// Whether `bytes` of buffers fit in half the memory that the machine has
// available now. The other half stays for the system and whatever else
// runs. Affordable returns true when it cannot read the available memory.
[[nodiscard]] bool Affordable(base::quantity::Bytes bytes);

// The rate of a plain copy of each of `films`, one after another, into `into`:
// the roofline of their merge, in bytes of `films` read per second. `into` is
// as large as each film, and the copy overwrites it. The rate is that of the
// median copy. CopyRate repeats the copy for 0.2 s, and at least three times.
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
