// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Direct light: the light that goes from a lamp to a surface, and from the
// surface straight to the camera. This file computes it for one path, at the
// first surface its camera ray meets. This file also owns the theory of light
// transport, as far as umbra renders it.
//
// Single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device lays
// out its paths, and walks them through these steps, in its own way
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// The rendering equation. What a camera sees at a point of a surface is the
// light the surface gives off itself, plus the light it receives and scatters
// toward the camera. In symbols, the radiance that leaves the point x along ωₒ
// is
//
//   L_o(x, ωₒ) = L_e(x, ωₒ) + ∫ f(ωᵢ, ωₒ) L_i(x, ωᵢ) |cos θᵢ| dωᵢ
//
// - L_e is the radiance the surface emits: a light's, and 0 for any other.
// - The integral adds up every direction ωᵢ that light arrives from.
// - f is the BSDF, how much of that light goes along ωₒ
//   (include/umbra/material/lambert.h).
// - L_i is the radiance that arrives along ωᵢ.
// - θᵢ is the angle between ωᵢ and the normal at x. A slanted beam spreads over
//   more surface, so it lights each piece of it less, by |cos θᵢ|.
//
// What arrives at x left another point, so L stands on both sides. Light may go
// from surface to surface many times before it reaches the camera.
//
// Direct light is the part that comes straight from a light. The camera sees
// L_e when its ray meets a light. At a surface, direct light is
//
//   L_d(x, ωₒ) = ∫ f(ωᵢ, ωₒ) V(x, y) L_e(y, −ωᵢ) |cos θᵢ| dωᵢ
//
// Here y is the point of a light that lies along ωᵢ. The visibility V is 1 when
// nothing stands between x and y, and 0 when something does. The shape of
// another light stands in the way as a surface does. The light that comes by
// way of other surfaces is indirect light (include/umbra/integrator/
// indirect_light.h). A path estimates direct light at each of its vertices.
//
// The estimate. Each vertex draws one point y on one light, which gives one
// direction ωᵢ of density p (include/umbra/light/light_sampling.h). It computes
//
//   f(ωᵢ, ωₒ) L_e(y, −ωᵢ) |cos θᵢ| V(x, y) / p(ωᵢ)
//
// The mean of that number over a pixel's paths approaches L_d
// (include/umbra/sampling/sampler.h). V is the costly part: it takes a shadow
// ray from x to y. So V comes last, and only when the rest is not 0. The ray
// the BSDF draws for the path to go on may meet a light too, so the two
// estimates are weighed against each other
// (include/umbra/integrator/path_throughput.h).
//
// An example. A light of 1 nit fills 0.5 steradian straight above a matte
// surface of albedo 0.5. Drawn evenly over that patch, p is 2 per steradian,
// and one estimate is 0.5/π · 1 · 1 / 2 = 0.08 nits, before its weight.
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

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/color.h"
#include "umbra/integrator/path_throughput.h"
#include "umbra/light/emitter.h"
#include "umbra/light/light_sampling.h"
#include "umbra/material/lambert.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/reach.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/sampled_density.h"
#include "umbra/sampling/sampler.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The uniform numbers that draw a light for the vertex of the path whose
// numbers `sampler` draws. Each quantity has a domain of its own, so it is
// independent of the samples of the camera ray, and of the other vertices.
UMBRA_HOST_DEVICE [[nodiscard]] inline light::LightUniforms DrawLightUniforms(
    const sampling::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 1> choice{};
  std::array<float, 2> point{};
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kLightChoice))
      .drawSample<1>(choice.data());
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kLightPoint))
      .drawSample<2>(point.data());
  return {.choice = choice.front(), .point = {point.front(), point.back()}};
}

// Whether `light` is 0 at every wavelength. Such light needs no shadow ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsBlack(
    const spectrum::SampledSpectrum& light) UMBRA_NONBLOCKING {
  return light == spectrum::SampledSpectrum();
}

// f L_e |cos θᵢ| / p, the estimate of L_d without V, weighed against the BSDF
// and carried through `path`: what `sample` sends along `outgoing` by way of
// the surface of `bsdf`, if nothing stands between them. Finite and not
// negative. 0 where the light gives nothing, and where it lies behind the
// surface. Also 0 where the quotient exceeds kMostLight, as for a light that
// touches the surface. `Bsdf` is a material's BSDF, such as Lambert's.
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum
UnoccludedLight(const PathWeight& path, const Bsdf& bsdf,
                const math::Directionf<math::World>& outgoing,
                const light::LightSample& sample) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum carried =
      std::fabs(math::Cosine(bsdf.normal(), sample.direction)) *
      (bsdf(sample.direction, outgoing) * sample.radiance);
  if (IsBlack(carried)) {
    return {};
  }
  return LightSampled(path, carried, sample.density,
                      bsdf.Density(sample.direction, outgoing));
}

// A ray that asks whether anything stands between two points. It goes from
// `origin`, at t = 0, to `origin` + `direction`, at t = 1. Both ends lie off
// their surfaces.
struct ShadowRay {
  math::Pointf<math::World> origin;
  // Not of unit length.
  math::Vectorf<math::World> direction;
};

// One end of a shadow ray, on a surface: the point, the normal of the side the
// ray is on, and how large the numbers are that placed the point.
struct RayEnd {
  math::Pointf<math::World> point;
  math::Normalf<math::World> normal;
  math::Reach reach;
};

// The shadow ray from `shaded` to `on_light`. Each end is moved off its surface
// by the bound on its rounding (include/umbra/math/reach.h). The ray's far end
// is computed from its origin, so the light's end also counts the size of the
// shaded point.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShadowRay ShadowRayBetween(
    const RayEnd& shaded, const RayEnd& on_light) UMBRA_NONBLOCKING {
  const math::Pointf<math::World> origin =
      math::OffSurface(shaded.point, shaded.normal, shaded.reach);
  const math::Pointf<math::World> end =
      math::OffSurface(on_light.point, on_light.normal,
                       on_light.reach + math::Reach(shaded.point));
  return {.origin = origin, .direction = end - origin};
}

// A point of a surface that a path met, as direct light shades it.
struct ShadedPoint {
  // The point, and the normal of the side the path is on.
  RayEnd surface;
  // Toward where the path came from.
  math::Directionf<math::World> outgoing;
  // The albedo of the surface, linear RGB in ACEScg.
  device::Color base_color;
  // The time of the path, from 0 when the shutter opens to 1 when it closes.
  float time = 0.0F;
};

// The light of one sample, and the shadow ray it waits for.
struct DirectLight {
  // What the surface sends on if nothing blocks the light; may be black.
  spectrum::SampledSpectrum light;
  // The ray from the surface to the light; unread when the light is black.
  ShadowRay shadow_ray;
};

// A vertex of a path, as it is shaded.
struct PathVertex {
  // The surface the path met.
  ShadedPoint shaded;
  // The wavelengths the path carries.
  spectrum::PathWavelengths wavelengths;
  // What the path carries to the vertex.
  PathWeight path;
};

// The BSDF of the fallback material at `vertex`: matte, of the albedo of its
// surface, at its wavelengths, uplifted by `tables`.
UMBRA_HOST_DEVICE [[nodiscard]] inline material::Lambert<math::World> BsdfAt(
    const PathVertex& vertex,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  return {spectrum::Uplift(vertex.shaded.base_color,
                           spectrum::SpectralKind::kReflectance,
                           vertex.wavelengths, tables),
          vertex.shaded.surface.normal};
}

// One estimate of L_d at `vertex`, of the surface `bsdf`, without V, carried
// through the path. It draws a point on one of `lights` at `uniforms`. Black
// when no light gives any.
UMBRA_HOST_DEVICE [[nodiscard]] inline DirectLight SampleDirectLight(
    const PathVertex& vertex, const material::Lambert<math::World>& bsdf,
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

// f L_e |cos θᵢ| / p, the estimate of L_d without V: what `sample` sends along
// `outgoing` by way of the surface of `bsdf`, if nothing stands between them.
// Finite and not negative. 0 where the light gives nothing, and where it lies
// behind the surface. Also 0 where the quotient exceeds kMostLight, as for a
// light that touches the surface.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum
UnoccludedLight(const material::Lambert<math::World>& bsdf,
                const math::Directionf<math::World>& outgoing,
                const light::LightSample& sample) UMBRA_NONBLOCKING {
  using Density = sampling::SolidAngleDensity<math::World>;
  const spectrum::SampledSpectrum carried =
      std::fabs(math::Cosine(bsdf.normal(), sample.direction)) *
      (bsdf(sample.direction, outgoing) * sample.radiance);
  if (IsBlack(carried)) {
    return {};
  }
  const auto& [first, second, third, fourth] = carried.Lanes();
  const std::array<float, sampling::kPathWavelengths> lanes =
      sample.density.Visit(
          [&](const sampling::SpectralDensity<Density>& density) {
            const Density drawn = density.Mean();
            return std::array{
                first / drawn,
                second / drawn,
                third / drawn,
                fourth / drawn,
            };
          },
          // A delta's density cancels the light's own.
          [&](sampling::Delta /*delta*/) { return carried.Lanes(); });
  // A NaN compares false, so it gives no light either.
  const bool bounded =
      std::get<0>(lanes) <= kMostLight && std::get<1>(lanes) <= kMostLight &&
      std::get<2>(lanes) <= kMostLight && std::get<3>(lanes) <= kMostLight;
  return bounded ? spectrum::SampledSpectrum(lanes)
                 : spectrum::SampledSpectrum();
}

// One estimate of L_d at `shaded`, at `wavelengths`, without V. It draws a
// point on one of `lights` at `uniforms`. The surface is the fallback
// material's, matte, of the albedo of `shaded`. Black when no light gives any.
UMBRA_HOST_DEVICE [[nodiscard]] inline DirectLight SampleDirectLight(
    const ShadedPoint& shaded, const spectrum::PathWavelengths& wavelengths,
    const light::LightUniforms& uniforms, const light::EmitterTable& lights,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  if (lights.cumulative.empty()) {
    return {};
  }
  const light::LightSample sample =
      light::SampleLight(lights,
                         {
                             .point = shaded.surface.point,
                             .time = shaded.time,
                         },
                         wavelengths, uniforms, tables);
  if (IsBlack(sample.radiance)) {
    return {};
  }
  const material::Lambert<math::World> bsdf(
      spectrum::Uplift(shaded.base_color, spectrum::SpectralKind::kReflectance,
                       wavelengths, tables),
      shaded.surface.normal);
  return {
      .light = UnoccludedLight(bsdf, shaded.outgoing, sample),
      .shadow_ray = ShadowRayBetween(
          shaded.surface,
          {
              .point = sample.point,
              .normal = sample.normal,
              .reach = light::EmitterAt(lights, sample.emitter).reach,
          }),
  };
}

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
