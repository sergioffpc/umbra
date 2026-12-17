// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Indirect light is the light that reaches a surface by way of other
// surfaces. This file draws the ray along which a path goes on from a vertex.
// The code is single-source, on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device
// walks its paths from vertex to vertex in its own way
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// The rendering equation has L on both sides: the light that a point
// receives is the light that other points send
// (include/umbra/integrator/direct_light.h). A path follows that recursion
// backward, from the camera:
//
// 1. The camera's ray meets a surface at x₁.
// 2. At x₁, the path estimates the direct light. The BSDF draws a direction
//    ωᵢ (include/umbra/material/bsdf_sample.h).
// 3. The ray along ωᵢ meets x₂. The path does the same there, and so on.
//
// Each vertex adds its direct light, times the throughput of the vertices
// before it (include/umbra/integrator/path_throughput.h). The ray of step 2
// may also meet a light. That light adds to the path, weighed against the
// direct light of step 2. The path ends where its ray meets nothing or meets
// a light. Russian roulette may also end it.
//
// A light absorbs: a path that meets one ends there. A light's shape is not
// a surface, and reflects nothing.
//
// An example. Two matte walls of albedo 0.5 face each other under a light.
// The first vertex adds its direct light, D. Its ray meets the other wall,
// which adds its own direct light, times 0.5. The ray from there meets the
// first wall again, and so on. If each wall gets the same D, the sum is
// D (1 + 0.5 + 0.25 + …) = 2 D.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/integrator/direct_light.h"
#include "umbra/integrator/path_throughput.h"
#include "umbra/material/bsdf_sample.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/reach.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/sampler.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The uniform numbers of one bounce, each in [0, 1).
struct BounceUniforms {
  // The two that draw the BSDF's direction.
  math::Point2f<math::UnitSquare> direction;
  // The one that plays the roulette.
  float roulette = 0.0F;
};

// The uniform numbers of the bounce from one vertex. `sampler` draws the
// vertex's numbers. Each uniform number has a domain of its own.
UMBRA_HOST_DEVICE [[nodiscard]] inline BounceUniforms DrawBounceUniforms(
    const sampling::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 2> direction{};
  std::array<float, 1> roulette{};
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kBsdfDirection))
      .drawSample<2>(direction.data());
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kRoulette))
      .drawSample<1>(roulette.data());
  return {
      .direction = {direction.front(), direction.back()},
      .roulette = roulette.front(),
  };
}

// The sampler of the vertex after the one of `sampler`. So the numbers of a
// vertex depend only on the pixel, the pass and the bounce.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampling::Sampler NextVertex(
    const sampling::Sampler& sampler) UMBRA_NONBLOCKING {
  return sampler.newDomain(
      static_cast<int>(sampling::SampleDomain::kNextVertex));
}

// The ray along which a path goes on, and what the path carries along it.
struct Continuation {
  // Where the ray starts: the vertex, moved off its surface.
  math::Pointf<math::World> origin;
  // The ray's direction, of unit length.
  math::Directionf<math::World> direction;
  // What the path carries along the ray.
  Bounce bounce;
};

// The ray along which the path at `vertex` goes on after `bounces` bounces.
// `bsdf` draws the ray at `uniforms`. The result is none in three cases: the
// BSDF draws nothing, the path carries nothing further, or Russian roulette
// ends the path. `Bsdf` is a material's BSDF, such as Lambert's.
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Continuation> ContinuePath(
    const PathVertex& vertex, const Bsdf& bsdf, const BounceUniforms& uniforms,
    std::uint32_t bounces) UMBRA_NONBLOCKING {
  const ShadedPoint& shaded = vertex.shaded;
  const std::optional<material::BsdfSample<math::World>> sample =
      bsdf.Sample(shaded.outgoing, uniforms.direction);
  if (!sample.has_value()) {
    return std::nullopt;
  }
  const std::optional<Bounce> scattered = Scatter(vertex.path, *sample);
  if (!scattered.has_value()) {
    return std::nullopt;
  }
  const std::optional<PathWeight> survivor =
      Roulette(scattered->path, bounces, uniforms.roulette);
  if (!survivor.has_value()) {
    return std::nullopt;
  }
  // The ray starts off the side of the surface its direction points to.
  const math::Normalf<math::World>& normal = shaded.surface.normal;
  const bool above = math::Cosine(normal, sample->incoming) > 0.0F;
  return Continuation{
      .origin = math::OffSurface(shaded.surface.point, above ? normal : -normal,
                                 shaded.surface.reach),
      .direction = sample->incoming,
      .bounce = {.path = *survivor, .scattering = scattered->scattering},
  };
}

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
