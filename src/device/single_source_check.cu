// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A kernel that calls the single-source code, for nvcc to compile it: camera
// rays, the pixel filter, the sampler, the light shapes and the film.
// Nothing runs it. Single-source code is written once and compiled by clang
// for the CPU devices and by nvcc for the GPU devices (see
// include/umbra/device/single_source.h); a function that only the CPU
// calls would otherwise never meet nvcc, and could drift out of what nvcc
// accepts unseen. Building this file makes the build fail as soon as one
// of them does. Its arithmetic means nothing: each result feeds the output
// only so that no call is left unused.

#include <cstdint>

#include "umbra/device/camera_rays.h"
#include "umbra/device/film.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/pixel_filter.h"
#include "umbra/device/sampler.h"

namespace umbra::device {

// Calls every single-source entry point once per thread: a camera ray from
// the sampler's samples, its intersection with a light's shape, the pixel
// filter's density and sampling, and a placeholder pixel of one pass taken
// into a film of 32 × 1 pixels at `out`, whose running means it then
// updates.
__global__ void CallSingleSource(const CameraModel* model, const void* cache,
                                 const LightShape* shape,
                                 const FilmLayout* layout, float* out) {
  const auto column = static_cast<std::int32_t>(threadIdx.x);
  const Sampler sampler(column, 0, 0, 0, cache);
  const CameraRay ray =
      GenerateRay(*model, column, 0, DrawCameraSamples(sampler));
  const ShapeRay local{
      .origin = ray.origin,
      .direction = ray.direction,
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const ShapeHit hit = Intersect(*shape, local);
  out[threadIdx.x] = hit.distance + PixelFilterDensity(ray.time) +
                     SamplePixelFilter(ray.time, ray.time).x;
  const PixelSampling sampling{
      .camera = model,
      .sampler_cache = cache,
      .passes = {.first = 0, .end = 1},
  };
  const auto trace = [&](const CameraRay&) {
    return FirstHit{.distance = hit.distance, .normal = hit.normal};
  };
  const auto occluded = [](const ShadowRay&) { return false; };
  const PixelWindow window{.x_min = 0, .y_min = 0, .x_end = 32, .y_end = 1};
  AccumulatePixel(
      PlaceholderPixel(sampling, {}, Imath::V2i(column, 0), trace, occluded),
      {.before = 1, .batch = sampling.passes.size()},
      PixelIndex(window, column, 0), *layout,
      {out, PixelIndex(window, window.x_end - 1, 0) + 1});
}

}  // namespace umbra::device
