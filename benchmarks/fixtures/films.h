// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The films the merge benchmarks fold together, and the roofline they are
// read against. A film is the running mean a device renders a product
// into, one float32 plane per render var (see include/umbra/device/film.h);
// a render node merges its devices' films into the render buffers of a
// partial film, and the coordinator folds the render nodes' partial films
// into one (include/umbra/device/host_film.h,
// include/umbra/coordinator/film_fold.h). A merge reads every film once and
// reads and writes the buffers once per film, with a subtraction and a
// multiply-add per float: it does too little arithmetic per byte to be
// bound by anything but the memory's bandwidth.
//
// So a merge is measured against the fastest a machine moves the same
// bytes: a copy of each film, in turn, into the same buffers, which
// std::ranges::copy lowers to memmove. The ratio of the merge's rate to
// that copy's is its share of the roofline, the bandwidth limit of the
// roofline model (Williams, Waterman and Patterson, "Roofline: an
// insightful visual performance model for multicore architectures", CACM
// 52(4), 2009): near 100 % the merge is as fast as the memory lets it be,
// and only fewer bytes would make it faster.
//
// The data windows are 16:9, by height: 1080p (1920 × 1080), 4K (3840 ×
// 2160) and 8K (7680 × 4320). A film holds 1 var, the RGBA color a beauty
// render writes, or 4, the color with the albedo, the depth and the normal
// a denoiser reads (4 + 3 + 1 + 3 = 11 floats per pixel). An 8K film of 4
// vars is 1.46 GB, and a case that merges dozens of them does not fit every
// machine: Affordable tells a case whether its buffers do.

#ifndef UMBRA_BENCHMARKS_FIXTURES_FILMS_H_
#define UMBRA_BENCHMARKS_FIXTURES_FILMS_H_

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fixtures {

// Heights of the 16:9 data windows the cases merge over.
inline constexpr std::uint32_t k1080p = 1080;
inline constexpr std::uint32_t k4K = 2160;
inline constexpr std::uint32_t k8K = 4320;

// The layout of a film over a 16:9 window `height` pixels tall, holding
// `vars` vars: 1, the color, or 4, the color, albedo, depth and normal.
// Any other count takes the color alone.
[[nodiscard]] device::FilmLayout FilmLayoutOf(std::uint32_t height,
                                              std::uint32_t vars);

// The render buffers of the vars over `buffer`, one var per plane of
// `layout`, each the plane's floats: with the count plane, the first of
// `buffer`, what the render pass hands MergeFilms. `buffer` holds
// layout.floats floats.
[[nodiscard]] std::vector<device::FilmVar> FilmVarsOver(
    const device::FilmLayout& layout,
    std::span<float> buffer UMBRA_LIFETIMEBOUND);

// Whether `bytes` of buffers fit in half the memory the machine has
// available now, leaving the other half to the system and to whatever
// else runs; true when the available memory cannot be read.
[[nodiscard]] bool Affordable(std::uint64_t bytes);

// The rate, in bytes per second of `films` read, at which a plain copy copies
// each of `films` in turn into `into`, which is as large as each: the
// median of at least three runs, and of as many as fit in 0.2 s. It
// overwrites `into`.
[[nodiscard]] double CopyRate(std::span<const std::span<const float>> films,
                              std::span<float> into);

// Reports the rates of a merge that reads `bytes` of films per iteration,
// whose timed loop took `loop` of real time: "bytes_per_second", and
// "roofline", the merge's rate as a percentage of `copy_rate`, CopyRate
// over the same buffers.
void ReportMergeRates(benchmark::State& state, std::uint64_t bytes,
                      std::chrono::duration<double> loop, double copy_rate);

}  // namespace umbra::fixtures

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_BENCHMARKS_FIXTURES_FILMS_H_
