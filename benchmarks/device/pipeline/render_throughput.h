// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases: how many samples per second a device renders.
// Every kind of device runs them.
//
// A sample is one path of light, traced from the camera for one pixel. A
// pixel's value is the mean of its samples, and the more samples, the less
// noise is left in it: four times the samples halve the error, which shrinks as
// 1/√n with n samples. So samples per second say how fast an image gets clean.
// An image w pixels wide and h high, at s samples per pixel, takes this long:
//
//   w·h·s / rate seconds
//
// For example, 512 × 512 pixels at 16 samples per pixel are 4.2 million
// samples. At 100 million samples per second, they take 42 ms.
//
// What is timed. A case renders one render product (Device::Render). The device
// takes its sample passes from a ImageTileCounter
// (include/umbra/contract/pass/image_tile_counter.h), on the case's thread. The
// time holds the batches that the device takes, their renders, and the copy of
// its film to the host. It is what rendering a product costs a render node of
// one device, beyond the merge of the film. The scene is committed once, before
// any case times it.
//
// The cases cross four arguments:
//
// - scene: plane or cloud. The plane is two triangles that fill the view, so
//   every ray from the camera hits one at once. It measures what a pass costs
//   besides finding what the rays hit. The cloud is kCloudTriangles triangles
//   that fill the view. There, each ray goes down many levels of the device's
//   tree of boxes (include/umbra/device/memory/accel_update.h).
// - window: the pixels of each pass, enough to keep the device busy. 512 is a
//   512 × 512 preview. 1080 is a 1920 × 1080 frame, in the full suite only.
//   2160 is a 3840 × 2160 frame, 4K. Only cases that one kind of device adds
//   for itself use it.
// - passes: the samples per pixel, which the device takes in batches. 16 is a
//   preview's count. 256 is a final frame's, in the full suite only.
// - vars: how many quantities each sample writes. 1 is the color alone. 4 is
//   the color, the albedo (the share of light that a surface reflects), the
//   normal (the direction it faces) and the depth, which are the inputs of a
//   denoiser.
//
// Each case reports these figures beside the time:
//
// - samples: the samples per second, w·h·s over the time;
// - rays: the rays per second that the device traced, of every kind;
// - camera_rays, bounce_rays and shadow_rays: the rays per second of each kind
//   (include/umbra/contract/pass/ray_counts.h);
// - passes: the samples per pixel, s;
// - batches: the batches of one render;
// - allocs_per_batch: the allocations of one render over its batches;
// - occupancy: the share of the render's time that the device spent on batches;
// - waiting: the seconds per render that the device spent outside its batches.
//
// The rays tell how many surfaces the paths visit, which the samples hide: a
// slower sample may come from longer paths, or from a slower device. The rays,
// the batches and the allocations are counted in one render of their own, not
// in the timed ones.
//
// Occupancy and waiting. A device is outside its batches as the product starts,
// while it prepares the product, and as it ends, while it copies its film to
// the host. For example, with █ on a batch and · outside one:
//
//   gpu0  ·███████··   7 of 10 ms
//
// The occupancy is 7 / 10 = 0.7, and the waiting 3 ms.
//
// The allocs_per_batch figure is there to be read, not to pass or fail. A
// render may allocate as it starts and ends, and between batches, but never
// inside one (docs/adr/0003-no-allocations-on-the-hot-path.md). With more
// passes, a render has more batches, and what it allocates at its start and end
// is spread over more of them. So the figure should fall. A figure that holds
// as the passes grow points at the loop over the batches. Google Benchmark's
// own allocs_per_iter counts the allocations of each render.
//
// The warm-up. A device's first render also compiles or loads what the device
// renders with, such as OptiX's pipeline on a GPU. So every case renders for
// 1 s before its first timed render, on top of Google Benchmark's warm-up.
//
// The integrator, the code that says what a sample computes, is recorded with
// the results (benchmarks/main.cc). Times of two different integrators are
// never compared.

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
// asset. Its tree of boxes does not fit in the caches, the small fast memories
// beside the cores.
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
