// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases every kind of device runs: Device::Render of
// one render product over a PassCounter, the device alone taking every
// pass, in samples per second (see include/umbra/device/device.h for
// devices and products, and include/umbra/device/pass_counter.h for sample
// passes). A sample is one camera ray traced
// for one pixel, so samples per second is the rate a frame's noise falls
// at: a pixel's error shrinks as 1/√n with its n samples, and a frame of
// w·h pixels at s samples per pixel takes w·h·s / rate seconds.
//
// The scene is committed once, before any case times it, and stays
// committed while the cases render it; only Render is timed, around the
// call, so the time holds every batch the device takes from the counter,
// its renders and its copy of the film to the host, which is what a frame's
// render phase costs a device beyond the merge. The cases cross:
//
//   the scene     plane, the overhead of a pass with almost no
//                 traversal: two triangles, every ray a hit; cloud,
//                 kCloudTriangles triangles filling the view, so each ray
//                 descends a deep BVH;
//   window        512, a 512 × 512 preview, or 1080, a 1920 × 1080 frame,
//                 in the full suite only: the pixels each pass renders,
//                 which fill the device;
//   passes        16, a preview's samples per pixel, or 256, a final
//                 frame's, in the full suite only: the batches the device
//                 takes;
//   vars          1, color alone, or 4, color, albedo, normal and depth,
//                 a denoiser's inputs: the floats each sample writes;
//   display       0, the film copied to the host once, at the end, or 1,
//                 after every batch, as a display shows the passes as they
//                 go; 1 at 16 passes only, since a copy per batch costs
//                 the same share of a batch whatever the batches.
//
// and report, beside the time:
//
//   samples           the samples per second, w·h·s over the time;
//   passes            the samples per pixel, s;
//   batches           the batches the device took, from a render that
//                     records them;
//   allocs_per_batch  the allocations of one render over its batches,
//                     informative: a render may allocate as it starts and
//                     ends, between batches, but not inside one
//                     (docs/adr/0003-no-allocations-on-the-hot-path.md),
//                     so a figure that holds as the passes grow from 16
//                     to 256, and the batches with them, points at the
//                     loop over the batches;
//   display_overhead  with display 1, how much slower the render is than
//                     the same render without a display, in percent, both
//                     timed in each iteration, one after the other.
//
// A device's first render JIT-compiles or loads what it renders with, as
// OptiX does its pipeline, so every case renders for 1 s before its first
// timed render, besides the warm-up every case takes. The integrator the
// context records (benchmarks/main.cc) says what a sample computes: a series
// timed with one integrator is never compared with one timed with another.

#ifndef UMBRA_BENCHMARKS_DEVICE_RENDER_THROUGHPUT_H_
#define UMBRA_BENCHMARKS_DEVICE_RENDER_THROUGHPUT_H_

#include <benchmark/benchmark.h>

#include <cstdint>
#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The scene a render throughput case renders, from benchmarks/fixtures/.
enum class RenderedScene : std::uint8_t {
  // fixtures::Plane: two triangles that fill the view.
  kPlane,
  // fixtures::Cloud of kCloudTriangles triangles.
  kCloud,
};

// The triangles of the cloud: a million, the size of a modest production
// asset, whose BVH is deeper than the caches.
inline constexpr std::uint32_t kCloudTriangles = 1'000'000;

// Builds `scene` and commits it to `device`, which holds nothing; the
// scene is dropped once committed, since the device keeps its own copy.
[[nodiscard]] std::expected<void, core::Error> CommitScene(Device& device,
                                                           RenderedScene scene);

// Times the render throughput case `state` names, its window, passes, vars
// and display read from its arguments, on `device`, which holds the
// case's scene committed (see the file's description).
void RenderThroughput(benchmark::State& state, Device& device);

// Registers `benchmark`'s cases over the windows, passes, vars and
// displays of the run's suite (bench::FullSuite), timed by
// RenderThroughput, with the micro defaults.
void RenderThroughputCases(benchmark::Benchmark* benchmark);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_BENCHMARKS_DEVICE_RENDER_THROUGHPUT_H_
