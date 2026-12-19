// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Direct light is the light that goes from a light to a surface, and from
// there on along the path. This file computes it at one vertex of a path. A
// vertex is a surface the path meets. This file also owns the theory of light
// transport: the rendering equation, which the other files point at.
//
// The code is single-source, on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device lays
// out its paths and walks them through these steps in its own way
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// The rendering equation. A camera sees two kinds of light at a point of a
// surface. One is the light that the surface gives off itself. The other is
// the light that the surface receives and scatters toward the camera. In
// symbols, the radiance that leaves the point x along ωₒ is
//
//   L_o(x, ωₒ) = L_e(x, ωₒ) + ∫ f(ωᵢ, ωₒ) L_i(x, ωᵢ) |cos θᵢ| dωᵢ
//
// - L_e is the radiance that the surface emits. It is a light's radiance,
//   and 0 for any other surface.
// - The integral adds up every direction ωᵢ that light arrives from.
// - f is the BSDF. It says how much of that light goes along ωₒ
//   (include/umbra/render/backend/material/lambert.h).
// - L_i is the radiance that arrives along ωᵢ.
// - θᵢ is the angle between ωᵢ and the normal at x. A slanted beam spreads
//   over more surface. So it lights each piece of the surface less, by
//   |cos θᵢ|.
//
// The light that arrives at x left another point. So L stands on both sides
// of the equation. Light may go from surface to surface many times before it
// reaches the camera.
//
// Direct light is the part that comes straight from a light. The camera sees
// L_e when its ray meets a light. At a surface, direct light is
//
//   L_d(x, ωₒ) = ∫ f(ωᵢ, ωₒ) V(x, y) L_e(y, −ωᵢ) |cos θᵢ| dωᵢ
//
// Here y is the point of a light that lies along ωᵢ. The visibility V is 1
// when nothing stands between x and y, and 0 when something does. The shape
// of another light blocks the way as a surface does. The light that comes by
// way of other surfaces is indirect light
// (include/umbra/render/backend/integrator/indirect_light.h). A path estimates
// direct light at each of its vertices.
//
// The estimate. Each vertex draws one point y on one light. That point gives
// one direction ωᵢ, of density p
// (include/umbra/render/backend/light/light_sampling.h). The vertex computes
//
//   f(ωᵢ, ωₒ) L_e(y, −ωᵢ) |cos θᵢ| V(x, y) / p(ωᵢ)
//
// The mean of that number over a pixel's paths approaches L_d
// (include/umbra/render/backend/sampler/sampler.h). V is the costly part: it
// takes a shadow ray from x to y. So V comes last, and only when the rest is
// not 0. The path goes on along a direction that the BSDF draws, and that ray
// may meet a light too. So the two estimates are weighed against each other
// (include/umbra/render/backend/integrator/path_throughput.h).
//
// An example. A light of 1 nit fills 0.5 steradian straight above a matte
// surface of albedo 0.5. A direction drawn evenly over that patch has p = 2
// per steradian. One estimate is then 0.5/π · 1 · 1 / 2 = 0.08 nits, before
// its weight.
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

// The uniform numbers that draw a light at one vertex of a path. `sampler`
// draws the path's numbers. The choice of light and the point on it each
// have a domain of their own. So they are independent of the camera ray's
// samples, and of the other vertices.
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

// Whether `light` is 0 at every wavelength. Black light needs no shadow ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsBlack(
    const spectrum::SampledSpectrum& light) UMBRA_NONBLOCKING {
  return light == spectrum::SampledSpectrum();
}

// The estimate f L_e |cos θᵢ| / p of L_d, without V. It is weighed against
// the BSDF and carried through `path`. It is the light that `sample` sends
// along `outgoing` by way of the surface of `bsdf`, if nothing blocks it.
//
// The result is finite and not negative. It is 0 where the light gives
// nothing, and where the light lies behind the surface. It is also 0 where
// the quotient exceeds kMostLight, as for a light that touches the surface.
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

// A ray that asks whether anything stands between two points. It goes from
// `origin`, at t = 0, to `origin` + `direction`, at t = 1. Both ends lie just
// off their surfaces.
struct ShadowRay {
  base::math::Pointf<base::math::World> origin;
  // Not of unit length.
  base::math::Vectorf<base::math::World> direction;
};

// One end of a shadow ray, on a surface. It holds the point and the normal of
// the side the ray is on. It also holds the reach: how large the numbers are
// that placed the point.
struct RayEnd {
  base::math::Pointf<base::math::World> point;
  base::math::Normalf<base::math::World> normal;
  base::math::Reach reach;
};

// The shadow ray from `shaded` to `on_light`. The function moves each end
// off its surface by the bound on its rounding
// (include/umbra/base/math/reach.h). The ray's far end is computed from its
// origin. So the bound at the light's end also counts the size of the shaded
// point.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShadowRay ShadowRayBetween(
    const RayEnd& shaded, const RayEnd& on_light) UMBRA_NONBLOCKING {
  const base::math::Pointf<base::math::World> origin =
      base::math::OffSurface(shaded.point, shaded.normal, shaded.reach);
  const base::math::Pointf<base::math::World> end =
      base::math::OffSurface(on_light.point, on_light.normal,
                             on_light.reach + base::math::Reach(shaded.point));
  return {.origin = origin, .direction = end - origin};
}

// A point of a surface that a path met, as direct light shades it.
struct ShadedPoint {
  // The point, and the normal of the side the path is on.
  RayEnd surface;
  // Toward where the path came from.
  base::math::Directionf<base::math::World> outgoing;
  // The albedo of the surface, linear RGB in ACEScg.
  base::colorimetry::Color base_color;
  // The time of the path, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
};

// The light of one sample, and the shadow ray it waits for.
struct DirectLight {
  // What the surface sends on if nothing blocks the light. It may be black.
  spectrum::SampledSpectrum light;
  // The ray from the surface to the light. It is unread when the light is
  // black.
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

// The BSDF of the fallback material at `vertex`. The BSDF is matte, with the
// albedo of the vertex's surface. `tables` uplifts that albedo to a spectrum
// at the vertex's wavelengths.
UMBRA_HOST_DEVICE [[nodiscard]] inline material::Lambert<base::math::World>
BsdfAt(const PathVertex& vertex,
       const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  return {spectrum::Uplift(vertex.shaded.base_color,
                           spectrum::SpectralKind::kReflectance,
                           vertex.wavelengths, tables),
          vertex.shaded.surface.normal};
}

// One estimate of L_d at `vertex`, for the surface `bsdf`, without V. The
// estimate is carried through the path. The function draws a point on one of
// `lights` at `uniforms`. The light is black when no light gives any.
UMBRA_HOST_DEVICE [[nodiscard]] inline DirectLight SampleDirectLight(
    const PathVertex& vertex, const material::Lambert<base::math::World>& bsdf,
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
