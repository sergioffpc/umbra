// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Direct light goes from a light to a surface without meeting another surface
// on the way, and from there on toward the camera. This file computes it where
// a path meets a surface. Such a point is called a vertex of the path
// (include/umbra/render/backend/integrator/indirect_light.h). This file owns
// the theory of light transport: the rendering equation, the cosine factor,
// direct light and the shadow ray.
//
// The question. A camera looks at a point x of a table. How bright does x look?
// That is the radiance that leaves x toward the camera. It is measured in nits
// (include/umbra/render/frontend/delegate/light.h). Two kinds of light leave x:
//
// - light that the surface gives off itself. A light does so, and a table gives
//   off none;
// - light that the surface receives, and sends on toward the camera.
//
// The second kind takes some work, because x receives light from many
// directions at once: from the lamp, from the walls, from the sky in the
// window.
//
// One direction. Take the light that arrives from one direction, called ωᵢ. The
// direction toward the camera is ωₒ. The normal is the direction straight up
// from the surface (include/umbra/base/math/values.h), and θᵢ is the angle
// between it and ωᵢ:
//
//      a lamp                 normal
//          ○                    ▲                    ◉ the camera
//              ╲                │                ╱
//                  ╲            │            ╱
//             ωᵢ       ╲     θᵢ │        ╱       ωₒ
//                          ╲    │    ╱
//    ───────────────────────────●───────────────────────────  the table
//                               x
//
// Three numbers, multiplied, say how much of that light goes on to the camera:
//
// 1. Lᵢ, the radiance that arrives along ωᵢ. It is how bright x sees that
//    direction.
// 2. |cos θᵢ|, the cosine factor. It makes slanted light count less, as the
//    next paragraph explains.
// 3. f, the BSDF of the surface. It says what share of the light from ωᵢ goes
//    along ωₒ, per steradian
//    (include/umbra/render/frontend/delegate/material.h).
//
// The cosine factor. A beam of light 1 m wide falls on a table. Straight from
// above, it lights a strip 1 m wide. Slanted by 60°, the same beam lights a
// strip 2 m wide:
//
//     straight from above          slanted by 60°
//
//         │  │  │  │          ╲     ╲     ╲     ╲
//         │  │  │  │             ╲     ╲     ╲     ╲
//         ▼  ▼  ▼  ▼                ╲     ╲     ╲     ╲
//    ─────━━━━━━━━━━─────      ─────━━━━━━━━━━━━━━━━━━━━─────
//            1 m                            2 m
//
// The beam carries the same light in both cases. On the right, that light
// spreads over twice the surface, so each piece of the surface gets half as
// much. Half is the cosine of 60° (include/umbra/base/math/direction.h). At 0°
// the cosine is 1, and the light counts whole. At 90° the light only grazes the
// surface. The cosine is 0, and the light counts for nothing.
//
// All directions. To add up the light of every direction, cut the directions
// around x into small pieces. The size of a piece is its solid angle, in
// steradians (include/umbra/render/backend/density/density.h). Each piece sends
// toward the camera:
//
//   radiance · BSDF · cosine · size of the piece
//
// For example, let the table be matte, and send back half of the light. Its
// BSDF is then 0.5/π = 0.159 per steradian
// (include/umbra/render/backend/material/lambert.h). The room is dark, but for
// two lamps of 100 nits. Each fills 0.1 steradian of what x sees:
//
// - The lamp straight above gives 100 · 0.159 · 1 · 0.1 = 1.59 nits.
// - The lamp at 60° gives 100 · 0.159 · 0.5 · 0.1 = 0.80 nits.
//
// So x looks 2.39 nits bright.
//
// The rendering equation. The smaller the pieces, the more exact the sum. A sum
// over ever smaller pieces is called an integral. It is written ∫, and dωᵢ is
// the size of one piece. With the light that the surface gives off, the light
// that leaves x is
//
//   L_o(x, ωₒ) = L_e(x, ωₒ) + ∫ f(ωᵢ, ωₒ) L_i(x, ωᵢ) |cos θᵢ| dωᵢ
//
// - L_o is the radiance that leaves x along ωₒ.
// - L_e is the radiance that the surface gives off. It is 0 for any surface but
//   a light.
// - The integral adds up the pieces of every direction ωᵢ.
//
// This is the rendering equation. It has a loop in it. The light that arrives
// at x left another point, such as a point of a wall. The same equation gives
// the light that leaves the wall, from the light that arrives there. So L
// stands on both sides, and light may go from surface to surface many times
// before it reaches the camera. A path follows that loop
// (include/umbra/render/backend/integrator/indirect_light.h).
//
// Direct light. Direct light is the part of the sum whose light comes straight
// from a light. Only the directions in which x faces a light count. Each of
// them ends at a point y of that light. Something may stand between x and y,
// and then x lies in its shadow:
//
//        ━━━●━━━  light              ━━━●━━━  light
//           │ y                         │ y
//           │                         ▄▄▄▄▄  a book
//           │ shadow ray                ▲
//           │                           │ shadow ray
//     ──────●──────               ──────●──────
//           x                           x
//     V = 1: x is lit             V = 0: x is in shadow
//
// A shadow ray is the ray from x to y that finds out. The visibility V is 1
// when the shadow ray meets nothing on its way, and 0 when it meets something.
// The shape of another light blocks the way as a surface does. Direct light is
// then
//
//   L_d(x, ωₒ) = ∫ f(ωᵢ, ωₒ) V(x, y) L_e(y, −ωᵢ) |cos θᵢ| dωᵢ
//
// where L_e(y, −ωᵢ) is the radiance that y sends toward x. The light that
// reaches x by way of other surfaces is indirect light.
//
// The estimate. A vertex does not add up all the pieces. It tries one point y,
// drawn at random, and lets it stand for all of them. Many paths each try
// another point, and the mean of their results approaches L_d. This is Monte
// Carlo estimation (include/umbra/render/backend/sampler/sampler.h). Each
// vertex does this:
//
// 1. It draws one light, and one point y on it. The point gives a direction ωᵢ,
//    of density p: how thickly the draws fall around that direction, per
//    steradian (include/umbra/render/backend/light/light_sampling.h).
// 2. It computes f(ωᵢ, ωₒ) L_e(y, −ωᵢ) |cos θᵢ| / p(ωᵢ).
// 3. When the result is not 0, the device traces the shadow ray. The result
//    counts only when nothing blocks it.
//
// Tracing a ray is the costly part. That is why V comes last.
//
// Dividing by p gives the one direction the size of all that it stands for. For
// example, a light of 1 nit fills 0.5 steradian straight above the table of
// before. The whole sum is 0.159 · 1 · 1 · 0.5 = 0.08 nits. A direction drawn
// evenly over that half steradian has p = 1 / 0.5 = 2 per steradian. The
// estimate is 0.159 · 1 · 1 / 2 = 0.08 nits, the same.
//
// A path may also find the light in another way: the ray along which it goes on
// may meet the light by itself. So the two ways share the light between them,
// each with a weight
// (include/umbra/render/backend/integrator/path_throughput.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device lays
// out its paths and walks them through these steps in its own way
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// Sources:
// - James T. Kajiya, "The Rendering Equation", Computer Graphics 20(4)
//   (SIGGRAPH 1986), doi:10.1145/15886.15902.
// - Peter Shirley, Changyaw Wang and Kurt Zimmerman, "Monte Carlo Techniques
//   for Direct Lighting Calculations", ACM Transactions on Graphics 15(1),
//   1996, doi:10.1145/226150.226151.

#pragma once

#include <array>
#include <cmath>
#include <tuple>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_sampling.h"
#include "umbra/render/backend/material/lambert.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// The random numbers that draw a light at one vertex of a path, each spread
// evenly over [0, 1). One number chooses the light, and two choose the point
// on it. `sampler` is the sampler of the vertex. The choice and the point
// each draw from a domain of their own, a separate set of random numbers
// (include/umbra/render/backend/sampler/sampler.h). So neither follows from
// the numbers of the camera ray, nor from those of another vertex.
UMBRA_HOST_DEVICE [[nodiscard]] inline light::LightUniforms DrawLightUniforms(
    const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 1> choice{};
  std::array<float, 2> point{};
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kLightChoice))
      .drawSample<1>(choice.data());
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kLightPoint))
      .drawSample<2>(point.data());
  return {.choice = choice.front(), .point = {point.front(), point.back()}};
}

// Whether `light` is 0 at each of the path's wavelengths. Such light adds
// nothing, so it needs no shadow ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsBlack(
    const spectrum::SampledSpectrum& light) UMBRA_NONBLOCKING {
  return light == spectrum::SampledSpectrum();
}

// What the light of `sample` adds to the path, if nothing blocks it. The
// light arrives at the surface of `bsdf`, which sends it along `outgoing`.
// The result is the estimate f L_e |cos θᵢ| / p of the file's description,
// without V. LightSampled gives it its share against the BSDF's own ray, and
// scales it by what `path` carries.
//
// The result is finite and not negative. It is 0 in three cases:
// - the light gives nothing toward the surface;
// - the light lies behind the surface;
// - the quotient exceeds kMostLight, as for a light that touches the
//   surface.
//
// `Bsdf` is a material's BSDF, such as Lambert's.
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum
UnoccludedLight(const PathWeight& path, const Bsdf& bsdf,
                const base::math::Directionf<base::math::World>& outgoing,
                const light::LightSample& sample) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum carried =
      std::fabs(base::math::Cosine(bsdf.normal(), sample.direction)) *
      (bsdf(sample.direction, outgoing) * sample.radiance);
  if (IsBlack(carried)) {
    return {};
  }
  return LightSampled(path, carried, sample.density,
                      bsdf.Density(sample.direction, outgoing));
}

// A ray that asks whether anything stands between a surface and a light (see
// the file's description). It goes from `origin` to `origin` + `direction`,
// and no farther. Both ends lie a little off their surfaces, so that the ray
// meets neither (include/umbra/base/math/reach.h).
struct ShadowRay {
  base::math::Pointf<base::math::World> origin;
  // From the start to the end of the ray. Its length is the distance between
  // the two, so the ray parameter t runs from 0 to 1
  // (include/umbra/base/math/ray.h).
  base::math::Vectorf<base::math::World> direction;
};

// One end of a shadow ray, on a surface.
struct RayEnd {
  base::math::Pointf<base::math::World> point;
  // The normal of the side that the ray is on.
  base::math::Normalf<base::math::World> normal;
  // How large the numbers are that placed the point. The rounding error of
  // the point grows with them (include/umbra/base/math/reach.h).
  base::math::Reach reach;
};

// A point of a surface that a path met, and where the rays that leave it
// start. Each start lies a little off the surface, on one side of it, so
// that a ray that leaves from it toward that side does not meet the surface
// again (include/umbra/base/math/reach.h). The device that met the surface
// finds the starts, since how far off they lie depends on how its test of
// the surface rounds:
//
//              front ●        the side of `normal`
//   ──────────────── ● ────── the surface, at `point`
//               back ●        the other side
struct SurfacePoint {
  base::math::Pointf<base::math::World> point;
  // The normal of the side the path is on.
  base::math::Normalf<base::math::World> normal;
  // Where a ray that leaves toward `normal` starts.
  base::math::Pointf<base::math::World> front;
  // Where a ray that leaves away from `normal` starts.
  base::math::Pointf<base::math::World> back;
};

// The shadow ray from `shaded` to `on_light`. It starts at the front of the
// shaded point, and ends off the light's surface, by the most that rounding
// may have misplaced that end (include/umbra/base/math/reach.h). The ray
// holds its far end as a step from its origin. So the rounding at the far end
// also grows with the numbers of the shaded point, and the reach there counts
// them too.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShadowRay ShadowRayBetween(
    const SurfacePoint& shaded, const RayEnd& on_light) UMBRA_NONBLOCKING {
  const base::math::Pointf<base::math::World> end =
      base::math::OffSurface(on_light.point, on_light.normal,
                             on_light.reach + base::math::Reach(shaded.point));
  return {.origin = shaded.front, .direction = end - shaded.front};
}

// A point of a surface that a path met, with what it takes to find how much
// light leaves it.
struct ShadedPoint {
  // The point, the normal of the side the path is on, and where the rays
  // that leave it start.
  SurfacePoint surface;
  // Toward where the path came from: ωₒ of the file's description.
  base::math::Directionf<base::math::World> outgoing;
  // The albedo of the surface, the share of the light that it sends back.
  // It is linear RGB in ACEScg.
  base::colorimetry::Color base_color;
  // The time of the path, within the shutter. A light that moves is met
  // where it is at that time.
  base::quantity::ShutterFraction time{0.0F};
};

// The light of one point drawn on a light, and the shadow ray that decides
// whether that light counts.
struct DirectLight {
  // What the surface sends on if nothing blocks the light. It may be black.
  spectrum::SampledSpectrum light;
  // The ray from the surface to the light. It is unread when the light is
  // black.
  ShadowRay shadow_ray;
};

// A vertex of a path: the point where it met a surface, and the path itself
// as it arrives there.
struct PathVertex {
  // The surface the path met.
  ShadedPoint shaded;
  // The wavelengths the path carries.
  spectrum::PathWavelengths wavelengths;
  // How much of the light found at the vertex reaches the camera
  // (include/umbra/render/backend/integrator/path_throughput.h).
  PathWeight path;
};

// The BSDF of the fallback material at `vertex`. It is that of a matte
// surface, with the albedo of the vertex's surface. The albedo is an RGB
// color, and the path carries wavelengths. So `tables` gives the albedo at
// each of them (include/umbra/render/backend/spectrum/uplift.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline material::Lambert<base::math::World>
BsdfAt(const PathVertex& vertex,
       const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  return {spectrum::Uplift(vertex.shaded.base_color,
                           spectrum::SpectralKind::kReflectance,
                           vertex.wavelengths, tables),
          vertex.shaded.surface.normal};
}

// Draws a point on one of `lights` with the random numbers `uniforms`, and
// computes the light that it adds to the path by way of `vertex`, whose BSDF
// is `bsdf`. These are steps 1 and 2 of the file's description. The caller
// traces the shadow ray. The light is black when no light gives any.
//
// `Bsdf` is a material's BSDF, such as Lambert's, or one that a guiding field
// guides (include/umbra/render/backend/integrator/guided_bsdf.h).
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline DirectLight SampleDirectLight(
    const PathVertex& vertex, const Bsdf& bsdf,
    const light::LightUniforms& uniforms, const light::EmitterTable& lights,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  if (lights.cumulative.empty()) {
    return {};
  }
  const ShadedPoint& shaded = vertex.shaded;
  const light::LightSample sample =
      light::SampleLight(lights,
                         {
                             .point = shaded.surface.point,
                             .time = shaded.time,
                         },
                         vertex.wavelengths, uniforms, tables);
  if (IsBlack(sample.radiance)) {
    return {};
  }
  return {
      .light = UnoccludedLight(vertex.path, bsdf, shaded.outgoing, sample),
      .shadow_ray = ShadowRayBetween(
          shaded.surface,
          {
              .point = sample.point,
              .normal = sample.normal,
              .reach = light::EmitterAt(lights, sample.emitter).reach,
          }),
  };
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
