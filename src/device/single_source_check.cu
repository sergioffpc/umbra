// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A kernel that calls the single-source code, for nvcc to compile it: camera
// rays, the pixel filter, the sampler, the light shapes, the film, and the
// directions of umbra::math that no other entry point calls.
// Nothing runs it. Single-source code is written once and compiled by clang
// for the CPU devices and by nvcc for the GPU devices (see
// include/umbra/core/single_source.h); a function that only the CPU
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
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

namespace umbra::device {

// Calls every single-source entry point once per thread: a camera ray from
// the sampler's samples, its intersection with a light's shape, the pixel
// filter's sampling, the cosine of the ray's direction with the checked
// construction's, and a placeholder pixel of one pass taken into a film of
// 32 × 1 pixels at `out`, whose running means it then updates.
__global__ void CallSingleSource(const CameraModel* model, const void* cache,
                                 const LightShape* shape,
                                 const FilmLayout* layout, float* out) {
  const auto column = static_cast<std::int32_t>(threadIdx.x);
  const Sampler sampler(column, 0, 0, 0, cache);
  const CameraRay ray =
      GenerateRay(*model, column, 0, DrawCameraSamples(sampler));
  // The camera ray in the space of a light placed at the identity.
  const math::Transformf<math::World, math::Light> world_to_light;
  const math::Transformf<math::Light, math::World> light_to_world;
  const ShapeRay local{
      .origin = world_to_light(ray.origin),
      .direction = world_to_light(ray.direction),
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const ShapeHit hit = Intersect(*shape, local);
  const auto down =
      math::Directionf<math::World>::FromUnit({0.0F, 0.0F, -1.0F});
  out[threadIdx.x] = hit.distance + SamplePixelFilter(ray.time, ray.time).x +
                     math::Cosine(ray.direction, -down);
  const PixelSampling sampling{
      .camera = model,
      .sampler_cache = cache,
      .passes = {.first = 0, .end = 1},
  };
  const auto trace = [&](const CameraRay&) {
    return FirstHit{
        .distance = hit.distance,
        .normal = light_to_world(hit.normal),
    };
  };
  const PixelWindow window{.x_min = 0, .y_min = 0, .x_end = 32, .y_end = 1};
  AccumulatePixel(PlaceholderPixel(sampling, column, 0, trace),
                  {.before = 1, .batch = sampling.passes.size()},
                  PixelIndex(window, column, 0), *layout,
                  {out, PixelIndex(window, window.x_end - 1, 0) + 1});
}

}  // namespace umbra::device
