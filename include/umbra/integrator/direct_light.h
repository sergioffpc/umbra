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
// Direct light stops at the first surface. The camera sees L_e when its ray
// meets a light. It sees L_d when its ray meets a surface:
//
//   L_d(x, ωₒ) = ∫ f(ωᵢ, ωₒ) V(x, y) L_e(y, −ωᵢ) |cos θᵢ| dωᵢ
//
// Here y is the point of a light that lies along ωᵢ. The visibility V is 1 when
// nothing stands between x and y, and 0 when something does. Light that comes
// by way of another surface is left out, so a corner that no light sees is
// black.
//
// The estimate. Each path draws one point y on one light, which gives one
// direction ωᵢ of density p (include/umbra/light/light_sampling.h). It computes
//
//   f(ωᵢ, ωₒ) L_e(y, −ωᵢ) |cos θᵢ| V(x, y) / p(ωᵢ)
//
// The mean of that number over a pixel's paths approaches L_d
// (include/umbra/sampling/sampler.h). V is the costly part: it takes a shadow
// ray from x to y. So V comes last, and only when the rest is not 0.
//
// An example. A light of 1 nit fills 0.5 steradian straight above a matte
// surface of albedo 0.5. Drawn evenly over that patch, p is 2 per steradian,
// and one estimate is 0.5/π · 1 · 1 / 2 = 0.08 nits.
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
#include "umbra/light/light_sampling.h"
#include "umbra/material/lambert.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/reach.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/sampled_density.h"
#include "umbra/sampling/sampler.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The uniform numbers that draw a light for the first hit of the path of
// `sampler`. Each quantity has a domain of its own, so it is independent of the
// samples of the camera ray.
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

// f L_e |cos θᵢ| / p, the estimate of L_d without V: what `sample` sends along
// `outgoing` by way of the surface of `bsdf`, if nothing stands between them.
// Finite and not negative. 0 where the light gives nothing, and where it lies
// behind the surface. Also 0 where the quotient overflows a float, as for a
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
  const bool finite = math::IsFinite(std::get<0>(lanes)) &&
                      math::IsFinite(std::get<1>(lanes)) &&
                      math::IsFinite(std::get<2>(lanes)) &&
                      math::IsFinite(std::get<3>(lanes));
  return finite ? spectrum::SampledSpectrum(lanes)
                : spectrum::SampledSpectrum();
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

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
