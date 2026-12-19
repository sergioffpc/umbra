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
// (include/umbra/render/backend/integrator/direct_light.h). A path follows that
// recursion backward, from the camera:
//
// 1. The camera's ray meets a surface at x₁.
// 2. At x₁, the path estimates the direct light. The BSDF draws a direction
//    ωᵢ (include/umbra/render/backend/material/bsdf_sample.h).
// 3. The ray along ωᵢ meets x₂. The path does the same there, and so on.
//
// Each vertex adds its direct light, times the throughput of the vertices
// before it (include/umbra/render/backend/integrator/path_throughput.h). The
// ray of step 2 may also meet a light. That light adds to the path, weighed
// against the direct light of step 2. The path ends where its ray meets nothing
// or meets a light. Russian roulette may also end it.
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

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/material/lambert.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// The uniform numbers of one bounce, each in [0, 1).
struct BounceUniforms {
  // The two that draw the BSDF's direction.
  base::math::Point2f<base::math::UnitSquare> direction;
  // The one that plays the roulette.
  float roulette = 0.0F;
};

// The uniform numbers of the bounce from one vertex. `sampler` draws the
// vertex's numbers. Each uniform number has a domain of its own.
UMBRA_HOST_DEVICE [[nodiscard]] inline BounceUniforms DrawBounceUniforms(
    const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 2> direction{};
  std::array<float, 1> roulette{};
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kBsdfDirection))
      .drawSample<2>(direction.data());
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kRoulette))
      .drawSample<1>(roulette.data());
  return {
      .direction = {direction.front(), direction.back()},
      .roulette = roulette.front(),
  };
}

// The sampler of the vertex after the one of `sampler`. So the numbers of a
// vertex depend only on the pixel, the pass and the bounce.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampler::Sampler NextVertex(
    const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  return sampler.newDomain(
      static_cast<int>(sampler::SampleDomain::kNextVertex));
}

// The ray along which a path goes on, and what the path carries along it.
struct Continuation {
  // Where the ray starts: the vertex, moved off its surface.
  base::math::Pointf<base::math::World> origin;
  // The ray's direction, of unit length.
  base::math::Directionf<base::math::World> direction;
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
  const std::optional<material::BsdfSample<base::math::World>> sample =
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
  const base::math::Normalf<base::math::World>& normal = shaded.surface.normal;
  const bool above = base::math::Cosine(normal, sample->incoming) > 0.0F;
  return Continuation{
      .origin = base::math::OffSurface(
          shaded.surface.point, above ? normal : -normal, shaded.surface.reach),
      .direction = sample->incoming,
      .bounce = {.path = *survivor, .scattering = scattered->scattering},
  };
}

// What a path does at a vertex: the light it draws there, and the ray along
// which it goes on.
struct VertexShading {
  // The light of a point drawn on a light, and the shadow ray it waits for.
  // The light is black when no light gives any, and needs no shadow ray.
  DirectLight direct;
  // The ray along which the path goes on, or none when the path ends there.
  std::optional<Continuation> next;
};

// Shades `vertex`, after `bounces` bounces. The surface has the fallback
// material's BSDF (BsdfAt). `sampler`, the sampler of the vertex, draws the
// point on one of `lights`, and then the BSDF's direction. The caller traces
// the shadow ray of the light, and moves the path to the sampler of the next
// vertex (NextVertex) when it goes on.
UMBRA_HOST_DEVICE [[nodiscard]] inline VertexShading ShadeVertex(
    const PathVertex& vertex, const sampler::Sampler& sampler,
    const light::EmitterTable& lights, const spectrum::SpectralTables& tables,
    std::uint32_t bounces) UMBRA_NONBLOCKING {
  const material::Lambert<base::math::World> bsdf = BsdfAt(vertex, tables);
  return {
      .direct = SampleDirectLight(vertex, bsdf, DrawLightUniforms(sampler),
                                  lights, tables),
      .next = ContinuePath(vertex, bsdf, DrawBounceUniforms(sampler), bounces),
  };
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
