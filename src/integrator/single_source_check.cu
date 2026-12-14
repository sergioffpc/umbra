// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A kernel that calls the single-source code of the rendering modules, for
// nvcc to compile it: the sampler (sampling), camera rays (camera), the pixel
// filter and the film's accumulation (film), the light shapes (light), the
// placeholder integrator (integrator), the film's layout (device), and the
// directions of umbra::math that no other entry point calls. It lives in
// the integrator, the module that depends on all the others.
// Nothing runs it. Single-source code is written once and compiled by clang
// for the CPU devices and by nvcc for the GPU devices (see
// include/umbra/core/single_source.h); a function that only the CPU
// calls would otherwise never meet nvcc, and could drift out of what nvcc
// accepts unseen. Building this file makes the build fail as soon as one
// of them does. Its arithmetic means nothing: each result feeds the output
// only so that no call is left unused.

#include <cstdint>

#include "umbra/camera/camera_rays.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/image.h"
#include "umbra/film/accumulation.h"
#include "umbra/film/pixel_filter.h"
#include "umbra/integrator/camera_samples.h"
#include "umbra/integrator/placeholder.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/sampling/sampler.h"

namespace umbra::integrator {

// Calls every single-source entry point once per thread: a camera ray from
// the sampler's samples, its intersection with a light's shape, the pixel
// filter's sampling, the cosine of the ray's direction with the checked
// construction's, and a placeholder pixel of one pass taken into a film of
// 32 × 1 pixels at `out`, whose running means it then updates.
__global__ void CallSingleSource(const camera::CameraModel* model,
                                 const void* cache,
                                 const light::LightShape* shape,
                                 const device::FilmLayout* layout, float* out) {
  const auto column = static_cast<std::int32_t>(threadIdx.x);
  const sampling::Sampler sampler(column, 0, 0, 0, cache);
  const camera::CameraRay ray =
      camera::GenerateRay(*model, column, 0, DrawCameraSamples(sampler));
  // The camera ray in the space of a light placed at the identity.
  const math::Transformf<math::World, math::Light> world_to_light;
  const math::Transformf<math::Light, math::World> light_to_world;
  const light::ShapeRay local{
      .origin = world_to_light(ray.origin),
      .direction = world_to_light(ray.direction),
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const light::ShapeHit hit = light::Intersect(*shape, local);
  const auto down =
      math::Directionf<math::World>::FromUnit({0.0F, 0.0F, -1.0F});
  out[threadIdx.x] = hit.distance +
                     film::SamplePixelFilter({ray.time, ray.time}).x() +
                     math::Cosine(ray.direction, -down);
  const PixelSampling sampling{
      .camera = model,
      .sampler_cache = cache,
      .passes = {.first = 0, .end = 1},
  };
  const auto trace = [&](const camera::CameraRay&) {
    return FirstHit{
        .distance = hit.distance,
        .normal = light_to_world(hit.normal),
    };
  };
  const device::PixelWindow window{
      .x_min = 0, .y_min = 0, .x_end = 32, .y_end = 1};
  film::AccumulatePixel(
      PlaceholderPixel(sampling, column, 0, trace),
      {.before = 1, .batch = sampling.passes.size()},
      device::PixelIndex(window, column, 0), *layout,
      {out, device::PixelIndex(window, window.x_end - 1, 0) + 1});
}

}  // namespace umbra::integrator
