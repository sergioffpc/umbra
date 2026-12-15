// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The placeholder integrator, which stands where the wavefront path tracer
// will (docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md):
// it traces each camera ray to its first hit and takes, rather than
// radiance (the flux a ray carries per unit projected area and solid angle,
// in W/(m²·sr); see src/delegate/light.h), the base color of what the ray
// meets, unlit: the base color of the material of the triangle it meets
// (include/umbra/material/base_color.h), or the color of the light whose
// shape it meets, and black where it meets nothing. It also takes that base
// color as the albedo, the distance to the first hit and the hit's geometric
// normal. Single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// It is a template over the trace of a camera ray, the one stage each
// backend implements its own way, by Embree on a CPU device and by OptiX on
// a GPU device: the rest, the samples, the ray and the mean, is the same
// code on both. Each device takes its value into its film
// (include/umbra/film/accumulation.h).

#pragma once

#include <array>
#include <cstdint>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/color.h"
#include "umbra/device/film_layout.h"
#include "umbra/film/accumulation.h"
#include "umbra/integrator/camera_samples.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/sampler.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The distance of a camera ray that meets nothing: infinite, as the t of one
// is (light::kNoHit).
inline constexpr core::Meters<float> kNoHitDistance(__builtin_huge_valf());

// The first hit of a camera ray, as a device's trace finds it.
struct FirstHit {
  // Along the ray; kNoHitDistance when it meets nothing.
  core::Meters<float> distance = kNoHitDistance;
  // The geometric normal, facing the ray: its dot product with the ray's
  // direction is not positive. When it meets nothing, which the distance
  // tells, a placeholder nothing reads: +Z, of unit length as every normal
  // is.
  math::Normalf<math::World> normal =
      math::Normalf<math::World>::Along({0.0F, 0.0F, 1.0F});
  // The base color of what it meets, linear RGB in ACEScg: its material's,
  // or a light's own color; 0 when it meets nothing.
  device::Color base_color;
};

// What the pixels of a batch are sampled with. It points into the device's
// own memory, and lives for the batch's render.
struct PixelSampling {
  // The product's camera model.
  const camera::CameraModel* camera;
  // The device's sampler cache, initialized (see
  // include/umbra/sampling/sampler.h).
  const void* sampler_cache;
  // The frame's number in the run (see device::FrameParameters). Without a
  // default, so that no backend leaves it out and draws every frame alike.
  std::uint32_t frame;
  // The passes of the batch: each pixel draws one sample per pass.
  device::PassBatch passes;
};

// The placeholder integrator's value of the pixel at `column` and `row` over
// the passes of `sampling`, whose camera rays `trace`, callable as
// FirstHit(const CameraRay&), finds the first hits of: the mean of the
// batch's samples, summed in registers. Pass s of frame f draws from the
// sampler of (column, row, frame f, index s), so a pixel gets the same
// samples on every device, whichever renders the pass, and others at
// another frame. An empty batch gives zeros, which UpdateMean then ignores.
template <typename Trace>
UMBRA_HOST_DEVICE [[nodiscard]] inline film::PixelValue PlaceholderPixel(
    const PixelSampling& sampling, std::int32_t column, std::int32_t row,
    const Trace& trace) UMBRA_NONBLOCKING {
  // A sum of colors, channel by channel.
  float red = 0.0F;
  float green = 0.0F;
  float blue = 0.0F;
  // A sum of normals, not one.
  math::Vectorf<math::World> normal;
  core::Meters<float> depth{0.0F};
  for (std::uint32_t index = sampling.passes.first; index < sampling.passes.end;
       ++index) {
    // The sampler of sample `index` of this pixel: the PMJ02 sequence's
    // index-th point, randomized for this pixel and this frame.
    const sampling::Sampler sampler(
        column, row, sampling::SamplerNumber(sampling.frame),
        sampling::SamplerNumber(index), sampling.sampler_cache);
    const camera::CameraRay ray = camera::GenerateRay(
        *sampling.camera, column, row, DrawCameraSamples(sampler));
    const FirstHit hit = trace(ray);
    if (hit.distance != kNoHitDistance) {
      red += std::get<0>(hit.base_color.rgb);
      green += std::get<1>(hit.base_color.rgb);
      blue += std::get<2>(hit.base_color.rgb);
      depth += hit.distance;
      normal = normal + hit.normal.AsVector();
    } else {
      // Infinite from now on: a later finite distance added to it leaves
      // it infinite, and so does the mean.
      depth = kNoHitDistance;
    }
  }
  // Every sample weighs 1 (filter importance sampling): the mean.
  const std::uint32_t samples = sampling.passes.size();
  const float scale = samples > 0 ? 1.0F / static_cast<float>(samples) : 0.0F;
  return {
      .color = {scale * red, scale * green, scale * blue, 1.0F},
      .albedo = {scale * red, scale * green, scale * blue},
      .depth = scale * depth,
      .normal = {scale * normal.x(), scale * normal.y(), scale * normal.z()},
  };
}

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
