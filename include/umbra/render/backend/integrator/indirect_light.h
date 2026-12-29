// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Indirect light is the light that reaches a surface by way of other surfaces.
// It is why the ceiling above a table lamp is not black, though the lamp's
// shade hides the lamp from it. This file draws the ray along which a path goes
// on from one surface to the next. It owns what a path, a bounce and indirect
// light are.
//
// The problem. How bright a point looks depends on the light that arrives there
// from every direction
// (include/umbra/render/backend/integrator/direct_light.h). Most directions end
// at another surface, such as a wall. To know how bright the wall is, the same
// question comes up at the wall, about all of its directions. It then comes up
// at each surface that the wall sees, and so on. With 100 directions at each
// point, two surfaces on there are 10,000 rays to follow, and three surfaces on
// there are 1,000,000.
//
// The solution. At each point, follow one direction alone, drawn at random. The
// chain of rays that comes out of it is a path. One path is a rough answer.
// Each pixel follows many paths, each in other directions, and the mean of
// their light approaches the right answer
// (include/umbra/render/backend/sampler/sampler.h).
//
// A path runs backward. Light goes from the lights to the camera. A path starts
// at the camera and goes toward the lights. Most of the light in a room never
// reaches the camera, and a path that starts at the camera does not waste time
// on it. The surfaces that a path meets are its vertices, x₁, x₂ and so on. At
// each vertex the path bounces: it goes on in another direction.
//
//                           ━━━●━━━━━●━━  light
//     camera ◉                ╱       ╲   │
//              ╲             ╱         ╲  │
//               ╲           ╱           ╲ │
//                ╲         ╱             ╲│
//                 ╲       ╱           ····● x₂
//                  ╲     ╱       ·····    │
//                   ╲   ╱   ·····         │ a wall
//                    ╲ ╱····              │
//     ────────────────●───────────────────┘
//                     x₁      the floor
//
// The two lines that end at the light are shadow rays. The dotted line is the
// ray of the bounce.
//
// The steps of a path:
//
// 1. The camera's ray meets a surface at x₁.
// 2. The path draws a point on a light, and a shadow ray asks whether x₁ sees
//    it. If so, the direct light of x₁ adds to the path
//    (include/umbra/render/backend/integrator/direct_light.h).
// 3. The BSDF of the surface draws a direction for the path to go on. It draws
//    more often the directions from which the surface sends on more light
//    (include/umbra/render/backend/material/bsdf_sample.h).
// 4. The ray in that direction meets the next surface, at x₂. The path takes
//    steps 2 to 4 there, and at every vertex after it.
//
// What a path adds up. Each surface passes on only a part of the light it
// receives. So the light found at a vertex counts by the share that the
// vertices before it pass on. That share is the path throughput
// (include/umbra/render/backend/integrator/path_throughput.h). For example, a
// path meets three matte surfaces that each send back half of the light:
//
//   vertex   direct light there   share that reaches the camera   adds
//   x₁       3 nits               1                               3 nits
//   x₂       2 nits               0.5                             1 nit
//   x₃       4 nits               0.5 · 0.5 = 0.25                1 nit
//
// The path has found 3 + 1 + 1 = 5 nits. The 3 nits of x₁ are direct light. The
// other 2 nits reach x₁ by way of other surfaces, so they are indirect light. A
// path does this at four wavelengths at once
// (include/umbra/render/backend/spectrum/wavelengths.h).
//
// The sum stays small, however long the paths are. Take two matte walls that
// face each other. Each sends back half of the light, and gets the same direct
// light D from a lamp. A path goes from one to the other and back. It adds D,
// then D/2, then D/4, and so on. The total approaches 2 D, and never passes it.
//
// Where a path ends. A path ends in one of these ways:
//
// - Its ray meets nothing. The path adds the light of the lights that surround
//   the scene, such as a dome, and ends
//   (include/umbra/render/backend/integrator/light_met.h).
// - Its ray meets a light. The path adds that light, with a weight that shares
//   it with step 2 of the vertex before, and ends. The shape of a light is not
//   a surface, and reflects nothing.
// - The BSDF draws no direction, or the path carries no light any further.
// - Russian roulette ends it, at random. A path that carries little light ends
//   more often (include/umbra/render/backend/integrator/path_throughput.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device walks
// its paths from vertex to vertex in its own way
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/guiding/chosen_region.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/guided_bsdf.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/material/lambert.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// The random numbers of one bounce, each spread evenly over [0, 1).
struct BounceUniforms {
  // The two that draw the direction in which the path goes on.
  base::math::Point2f<base::math::UnitSquare> direction;
  // The one that decides, by Russian roulette, whether the path goes on.
  float roulette = 0.0F;
};

// The random numbers of the bounce from one vertex. `sampler` is the sampler
// of the vertex. The direction and the roulette each draw from a domain of
// their own (include/umbra/render/backend/sampler/sampler.h).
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

// The sampler of the vertex after the one of `sampler`. Each vertex draws
// from a sampler of its own, so two vertices never share their random numbers.
// A vertex's numbers depend on the frame, the pixel, the pass and the bounce,
// and on nothing else. So every device draws the same ones.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampler::Sampler NextVertex(
    const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  return sampler.newDomain(
      static_cast<int>(sampler::SampleDomain::kNextVertex));
}

// The ray along which a path goes on, and what the path carries along it.
struct Continuation {
  // Where the ray starts: the vertex, moved off its surface so that the ray
  // does not meet it again (include/umbra/base/math/reach.h).
  base::math::Pointf<base::math::World> origin;
  // The ray's direction, of unit length.
  base::math::Directionf<base::math::World> direction;
  // What the path carries along the ray.
  Bounce bounce;
};

// The ray along which the path at `vertex` goes on, after the `bounces`
// bounces before this vertex. `bsdf` draws the ray with the random numbers
// `uniforms`. The result is none when the path ends at the vertex:
// - the BSDF draws no direction;
// - the path carries nothing further, or more than a float holds safely
//   (Scatter);
// - Russian roulette ends the path.
//
// `Bsdf` is a material's BSDF, such as Lambert's.
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Continuation> ContinuePath(
    const PathVertex& vertex, const Bsdf& bsdf, const BounceUniforms& uniforms,
    BounceCount bounces) UMBRA_NONBLOCKING {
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
      Roulette(scattered->path, bounces, uniforms.roulette,
               DrawnOverOwn(bsdf, *sample, shaded.outgoing));
  if (!survivor.has_value()) {
    return std::nullopt;
  }
  // The ray may leave from either side of the surface. It starts on the side
  // that its direction points to.
  const bool above =
      base::math::Cosine(shaded.surface.normal, sample->incoming) > 0.0F;
  return Continuation{
      .origin = above ? shaded.surface.front : shaded.surface.back,
      .direction = sample->incoming,
      .bounce = {.path = *survivor, .scattering = scattered->scattering},
  };
}

// What a path does at a vertex: the light it draws there, and the ray along
// which it goes on.
struct VertexShading {
  // The direct light of the vertex, and the shadow ray that decides whether
  // it counts. The light is black when no light gives any, and then needs no
  // shadow ray.
  DirectLight direct;
  // The ray along which the path goes on, or none when the path ends there.
  std::optional<Continuation> next;
};

// What a vertex reads of the scene while it shades, besides its own surface.
struct ShadingScene {
  // The lights that emit, from which the vertex draws one.
  light::EmitterTable lights;
  // The spectral tables of the device.
  const spectrum::SpectralTables* tables;
  // The guiding field of the frame, or null for none. With a field, the vertex
  // chooses its region once, and both the light it draws and the direction in
  // which the path goes on weigh the BSDF mixed with that region
  // (include/umbra/render/backend/integrator/guided_bsdf.h). Without one, the
  // vertex draws exactly the numbers and the light that it draws unguided.
  const guiding::GuidingField* UMBRA_NULLABLE field = nullptr;
};

namespace indirect_light_internal {

// ShadeVertex, with `bsdf` the BSDF at `vertex`.
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline VertexShading ShadeWith(
    const PathVertex& vertex, const Bsdf& bsdf, const sampler::Sampler& sampler,
    const ShadingScene& scene, BounceCount bounces) UMBRA_NONBLOCKING {
  return {
      .direct = SampleDirectLight(vertex, bsdf, DrawLightUniforms(sampler),
                                  scene.lights, *scene.tables),
      .next = ContinuePath(vertex, bsdf, DrawBounceUniforms(sampler), bounces),
  };
}

}  // namespace indirect_light_internal

// Shades `vertex`: does all that a path does at one surface. `bounces` counts
// the bounces before this vertex. The surface has the fallback material's
// BSDF (BsdfAt). `sampler` is the sampler of the vertex. The function draws a
// point on one of the lights of `scene`, and then the direction in which the
// path goes on, guided by the scene's guiding field if it has one. The caller
// does the rest:
// - it traces the shadow ray, and adds the light when nothing blocks it;
// - when the path goes on, it traces the next ray, and takes the sampler of
//   the next vertex (NextVertex).
//
// `Region` is how the device reads the region of the field that the vertex
// chooses (GuidedBsdf): a CPU device's ChosenRegion, or a GPU device's
// StreamedRegion.
template <typename Region = guiding::ChosenRegion>
UMBRA_HOST_DEVICE [[nodiscard]] inline VertexShading ShadeVertex(
    const PathVertex& vertex, const sampler::Sampler& sampler,
    const ShadingScene& scene, BounceCount bounces) UMBRA_NONBLOCKING {
  const material::Lambert<base::math::World> bsdf =
      BsdfAt(vertex, *scene.tables);
  if (scene.field == nullptr) {
    return indirect_light_internal::ShadeWith(vertex, bsdf, sampler, scene,
                                              bounces);
  }
  return indirect_light_internal::ShadeWith(
      vertex,
      Guide<Region>(bsdf, *scene.field, vertex.shaded.surface.point,
                    vertex.shaded.outgoing, DrawGuidingUniforms(sampler)),
      sampler, scene, bounces);
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
