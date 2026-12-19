// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases measure how many samples per second a device
// renders. Every kind of device runs them. A case times Device::Render of one
// render product over a PassCounter, and the device takes every pass alone.
// include/umbra/device/pipeline/device.h owns devices and products.
// include/umbra/contract/pass/pass_counter.h owns sample passes.
//
// A sample is one camera ray traced for one pixel. Samples per second is the
// rate at which a frame's noise falls. A pixel's error shrinks as 1/√n with
// its n samples. A frame of w·h pixels at s samples per pixel takes this long:
//
//   w·h·s / rate seconds
//
// The scene is committed once, before any case times it. It stays committed
// while the cases render it. Only the call to Render is timed. That time holds
// every batch the device takes from the counter, its renders, and its copy of
// the film to the host. It is what a frame's render phase costs a device,
// beyond the merge.
//
// The cases cross four arguments:
//
// - scene: plane or cloud. The plane is two triangles, and every ray hits.
//   It measures the overhead of a pass with almost no traversal. The cloud is
//   kCloudTriangles triangles that fill the view, so each ray descends a deep
//   BVH.
// - window: the pixels each pass renders, enough to fill the device. 512 is a
//   512 × 512 preview. 1080 is a 1920 × 1080 frame, in the full suite only.
//   2160 is a 3840 × 2160 frame, 4K. Only cases that one kind of device adds
//   for itself use it.
// - passes: the batches the device takes. 16 is a preview's samples per
//   pixel. 256 is a final frame's, in the full suite only.
// - vars: the floats each sample writes. 1 is color alone. 4 is color,
//   albedo, normal and depth, the inputs of a denoiser.
//
// Each case reports these figures beside the time:
//
// - samples: the samples per second, w·h·s over the time;
// - passes: the samples per pixel, s;
// - batches: the batches the device took, from a render that records them;
// - allocs_per_batch: the allocations of one render over its batches.
//
// The allocs_per_batch figure is informative. A render may allocate as it
// starts and ends, between batches, but never inside one
// (docs/adr/0003-no-allocations-on-the-hot-path.md). The batches grow with
// the passes from 16 to 256. A figure that holds as they grow points at the
// loop over the batches.
//
// A device's first render JIT-compiles or loads what it renders with. OptiX,
// for example, compiles its pipeline. So every case renders for 1 s before
// its first timed render, on top of Google Benchmark's warm-up. The context
// records the integrator (benchmarks/main.cc), which says what a sample
// computes. A series timed with one integrator is never compared with a
// series timed with another.

#pragma once

#include <benchmark/benchmark.h>

#include <cstdint>
#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// The scene a render throughput case renders, from benchmarks/fixtures/.
enum class RenderedScene : std::uint8_t {
  // fixtures::Plane: two triangles that fill the view.
  kPlane,
  // fixtures::Cloud of kCloudTriangles triangles.
  kCloud,
};

// The triangles of the cloud. A million is the size of a modest production
// asset, and its BVH is deeper than the caches hold.
inline constexpr std::uint32_t kCloudTriangles = 1'000'000;

// Builds `scene` and commits it to `device`, which holds nothing. The scene
// is dropped once committed, since the device keeps its own copy.
[[nodiscard]] std::expected<void, base::core::Error> CommitScene(
    Device& device, RenderedScene scene);

// Times the render throughput case `state` names on `device`. The case's
// arguments give its window, passes and vars. `device` holds the case's scene,
// already committed (see the file's description).
void RenderThroughput(benchmark::State& state, Device& device);

// Registers `benchmark`'s cases over the windows, passes and vars of the
// run's suite (bench::FullSuite). RenderThroughput times them, with the micro
// defaults.
void RenderThroughputCases(benchmark::Benchmark* benchmark);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
