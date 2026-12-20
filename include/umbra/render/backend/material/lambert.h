// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lambert's BSDF, the BSDF of an ideally matte surface. It is the BSDF of
// the fallback material. Every device shades every surface with it, in the
// base color of the surface's material. The code is single-source, runs on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
// include/umbra/render/frontend/delegate/material.h owns what a BSDF and an
// albedo are.
//
// A matte surface, such as chalk or plaster, looks equally bright from every
// side. It scatters the light it receives evenly over all directions.
//
// A BSDF f(ωᵢ, ωₒ) says how much of the light arriving along ωᵢ a surface
// sends along ωₒ. For a matte surface, f is one number for all directions.
// The albedo ρ sets that number. ρ is the fraction of the light that the
// surface sends back. Over the hemisphere, the light sent back adds up to
// ∫ f cos θₒ dωₒ = π f, and that sum must equal ρ. So:
//
//   f = ρ / π   when ωᵢ and ωₒ are on the same side of the surface
//   f = 0       when they are not, since no light goes through
//
// The fallback material sends back 18% of the light, so its f is 0.057 per
// steradian.
//
// ρ is the base color of the surface's material, taken at each wavelength of
// the path. See include/umbra/render/backend/material/base_color.h. Lambert's f
// has the two properties that every BSDF needs:
//
// - Reciprocity: swapping ωᵢ and ωₒ changes nothing, since light travels the
//   same in reverse.
// - Energy conservation: the surface never sends back more light than it
//   receives, as long as ρ is at most 1.
//
// Both sides of a surface reflect alike.
//
// Sampling. A path that leaves the surface draws its direction ωᵢ in
// proportion to cos θᵢ, on the side of ωₒ. See
// include/umbra/render/backend/material/bsdf_sample.h for what sampling a BSDF
// means. The density is
//
//   p(ωᵢ) = cos θᵢ / π   per steradian
//
// So f cos θᵢ / p = ρ. Each direction carries the albedo, and the BSDF adds
// no noise to the estimate. The density is the same at every wavelength. For
// example, a direction 60° from the normal has p = 0.5/π = 0.16.
//
// Malley's method draws the direction. It draws a point of the unit disk,
// then lifts the point onto the hemisphere above the disk. The disk is the
// hemisphere seen from above. So points spread evenly over the disk lift to
// directions spread as cos θ. With u and v two uniform numbers in [0, 1],
// the point has radius r = √u and angle φ = 2π v. It lifts to
// (r cos φ, r sin φ, √(1 − u)) about the normal. base::math::AboutAxis turns it
// there.
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering",
//   4th edition, MIT Press, 2023, section A.5.3: Malley's method.

#pragma once

#include <array>
#include <cmath>
#include <numbers>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::material {

// Lambert's BSDF about the normal of one surface point, in the coordinate
// space `Space`.
template <typename Space>
class Lambert {
 public:
  // The BSDF of a surface of albedo `reflectance`. The albedo lies within
  // [0, 1] at each wavelength. `normal` may point to either side of the
  // surface.
  UMBRA_HOST_DEVICE Lambert(const spectrum::SampledSpectrum& reflectance,
                            const base::math::Normalf<Space>& normal)
      UMBRA_NONBLOCKING : reflectance_(reflectance),
                          normal_(normal) {
    UMBRA_EXPECTS(
        base::math::IsWithinUnit(std::get<0>(reflectance.Lanes())) &&
            base::math::IsWithinUnit(std::get<1>(reflectance.Lanes())) &&
            base::math::IsWithinUnit(std::get<2>(reflectance.Lanes())) &&
            base::math::IsWithinUnit(std::get<3>(reflectance.Lanes())),
        "the uplift of a reflectance lies within [0, 1]");
  }

  // f(ωᵢ, ωₒ) per steradian, at each wavelength. `incoming` points to where
  // the light comes from. `outgoing` points to where the light goes.
  UMBRA_HOST_DEVICE [[nodiscard]] spectrum::SampledSpectrum operator()(
      const base::math::Directionf<Space>& incoming,
      const base::math::Directionf<Space>& outgoing) const UMBRA_NONBLOCKING {
    const bool reflected = base::math::Cosine(normal_, incoming) *
                               base::math::Cosine(normal_, outgoing) >
                           0.0F;
    return reflected ? std::numbers::inv_pi_v<float> * reflectance_
                     : spectrum::SampledSpectrum();
  }

  // The density with which Sample draws `incoming` for `outgoing`, at each
  // wavelength. The density is cos θᵢ / π on the side of `outgoing`, and 0
  // elsewhere.
  UMBRA_HOST_DEVICE
  [[nodiscard]] density::SpectralDensity<density::SolidAngleDensity<Space>>
  Density(const base::math::Directionf<Space>& incoming,
          const base::math::Directionf<Space>& outgoing) const
      UMBRA_NONBLOCKING {
    const float cosine = base::math::Cosine(normal_, incoming);
    const bool reflected =
        cosine * base::math::Cosine(normal_, outgoing) > 0.0F;
    return density::SpectralDensity(density::SolidAngleDensity<Space>(
        reflected ? std::fabs(cosine) * std::numbers::inv_pi_v<float> : 0.0F));
  }

  // Draws a direction for `outgoing` in proportion to cos θᵢ, as the file's
  // description says. `uniform` holds two numbers, each within [0, 1]. Sample
  // returns none when `outgoing` lies in the surface. It also returns none
  // when rounding lays the drawn direction in the surface.
  UMBRA_HOST_DEVICE [[nodiscard]] std::optional<BsdfSample<Space>> Sample(
      const base::math::Directionf<Space>& outgoing,
      const base::math::Point2f<base::math::UnitSquare>& uniform) const
      UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from the unit square");
    const float side = base::math::Cosine(normal_, outgoing);
    if (side == 0.0F) {
      return std::nullopt;
    }
    const base::math::Vectorf<Space> normal =
        std::copysign(1.0F, side) * normal_.AsVector();
    const float radius = std::sqrt(uniform.x());
    const base::quantity::Radians<float> angle(
        2.0F * std::numbers::pi_v<float> * uniform.y());
    const base::math::Directionf<Space> incoming = base::math::AboutAxis(
        normal, base::math::Vectorf<Space>(radius * base::math::Cos(angle),
                                           radius * base::math::Sin(angle),
                                           std::sqrt(1.0F - uniform.x())));
    const float cosine =
        base::math::Cosine(normal_, incoming) * std::copysign(1.0F, side);
    const float density = cosine * std::numbers::inv_pi_v<float>;
    if (!(density > 0.0F)) {
      return std::nullopt;
    }
    UMBRA_ENSURES(base::math::IsUnitLength(incoming),
                  "a direction is normalized after its sum");
    return BsdfSample<Space>{
        .incoming = incoming,
        .value = std::numbers::inv_pi_v<float> * reflectance_,
        .cosine = cosine,
        .density = density::SpectralDensity(
            density::SolidAngleDensity<Space>(density)),
    };
  }

  // The normal that the BSDF is about. See normal_.
  UMBRA_HOST_DEVICE [[nodiscard]] const base::math::Normalf<Space>& normal()
      const UMBRA_NONBLOCKING UMBRA_LIFETIMEBOUND {
    return normal_;
  }

 private:
  // ρ, the albedo at each wavelength of the path, within [0, 1].
  spectrum::SampledSpectrum reflectance_;
  // The surface's normal at the point. It may point to either side.
  base::math::Normalf<Space> normal_;
};

}  // namespace umbra::render::backend::material

UMBRA_ASSUME_NONNULL_END
