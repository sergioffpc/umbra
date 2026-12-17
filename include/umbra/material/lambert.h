// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lambert's BSDF, the BSDF of an ideally matte surface. It is the BSDF of
// the fallback material. A CPU device shades every surface with it, in the
// base color of the surface's material. The code is single-source, runs on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). src/delegate/material.h
// owns what a BSDF and an albedo are.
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
// the path. See include/umbra/material/base_color.h. Lambert's f has the two
// properties that every BSDF needs:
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
// include/umbra/material/bsdf_sample.h for what sampling a BSDF means. The
// density is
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
// (r cos φ, r sin φ, √(1 − u)) about the normal.
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering",
//   4th edition, MIT Press, 2023, section A.5.3: Malley's method.
// - Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler,
//   Max Liani and Ryusuke Villemin, "Building an Orthonormal Basis,
//   Revisited", Journal of Computer Graphics Techniques 6(1), 2017: the two
//   directions across the normal.

#pragma once

#include <array>
#include <cmath>
#include <numbers>
#include <optional>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/material/bsdf_sample.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/trigonometry.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::material {

namespace lambert_internal {

// The direction of `local` once +Z turns to `normal`. `local` is a vector of
// unit length, given about +Z. The two other axes are those of Duff et al.
// They need no square root and hold for any normal.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] inline math::Directionf<Space> AboutNormal(
    const math::Vectorf<Space>& normal,
    const math::Vectorf<Space>& local) UMBRA_NONBLOCKING {
  const float sign = std::copysign(1.0F, normal.z());
  const float inverse = -1.0F / (sign + normal.z());
  const float shared = normal.x() * normal.y() * inverse;
  const math::Vectorf<Space> across(
      1.0F + (sign * normal.x() * normal.x() * inverse), sign * shared,
      -sign * normal.x());
  const math::Vectorf<Space> along(
      shared, sign + (normal.y() * normal.y() * inverse), -normal.y());
  // The sum is normalized again, since rounding leaves it a few ulps off
  // unit length.
  return math::Normalized((local.x() * across) + (local.y() * along) +
                          (local.z() * normal))
      .direction;
}

}  // namespace lambert_internal

// Lambert's BSDF about the normal of one surface point, in the coordinate
// space `Space`.
template <typename Space>
class Lambert {
 public:
  // The BSDF of a surface of albedo `reflectance`. The albedo lies within
  // [0, 1] at each wavelength. `normal` may point to either side of the
  // surface.
  UMBRA_HOST_DEVICE Lambert(const spectrum::SampledSpectrum& reflectance,
                            const math::Normalf<Space>& normal)
      UMBRA_NONBLOCKING : reflectance_(reflectance),
                          normal_(normal) {
    UMBRA_EXPECTS(math::IsWithinUnit(std::get<0>(reflectance.Lanes())) &&
                      math::IsWithinUnit(std::get<1>(reflectance.Lanes())) &&
                      math::IsWithinUnit(std::get<2>(reflectance.Lanes())) &&
                      math::IsWithinUnit(std::get<3>(reflectance.Lanes())),
                  "the uplift of a reflectance lies within [0, 1]");
  }

  // f(ωᵢ, ωₒ) per steradian, at each wavelength. `incoming` points to where
  // the light comes from. `outgoing` points to where the light goes.
  UMBRA_HOST_DEVICE [[nodiscard]] spectrum::SampledSpectrum operator()(
      const math::Directionf<Space>& incoming,
      const math::Directionf<Space>& outgoing) const UMBRA_NONBLOCKING {
    const bool reflected =
        math::Cosine(normal_, incoming) * math::Cosine(normal_, outgoing) >
        0.0F;
    return reflected ? std::numbers::inv_pi_v<float> * reflectance_
                     : spectrum::SampledSpectrum();
  }

  // The density with which Sample draws `incoming` for `outgoing`, at each
  // wavelength. The density is cos θᵢ / π on the side of `outgoing`, and 0
  // elsewhere.
  UMBRA_HOST_DEVICE [[nodiscard]] sampling::SpectralDensity<
      sampling::SolidAngleDensity<Space>>
  Density(const math::Directionf<Space>& incoming,
          const math::Directionf<Space>& outgoing) const UMBRA_NONBLOCKING {
    const float cosine = math::Cosine(normal_, incoming);
    const bool reflected = cosine * math::Cosine(normal_, outgoing) > 0.0F;
    return sampling::SpectralDensity(sampling::SolidAngleDensity<Space>(
        reflected ? std::fabs(cosine) * std::numbers::inv_pi_v<float> : 0.0F));
  }

  // Draws a direction for `outgoing` in proportion to cos θᵢ, as the file's
  // description says. `uniform` holds two numbers, each within [0, 1]. Sample
  // returns none when `outgoing` lies in the surface. It also returns none
  // when rounding lays the drawn direction in the surface.
  UMBRA_HOST_DEVICE [[nodiscard]] std::optional<BsdfSample<Space>> Sample(
      const math::Directionf<Space>& outgoing,
      const math::Point2f<math::UnitSquare>& uniform) const UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from the unit square");
    const float side = math::Cosine(normal_, outgoing);
    if (side == 0.0F) {
      return std::nullopt;
    }
    const math::Vectorf<Space> normal =
        std::copysign(1.0F, side) * normal_.AsVector();
    const float radius = std::sqrt(uniform.x());
    const core::Radians<float> angle(2.0F * std::numbers::pi_v<float> *
                                     uniform.y());
    const math::Directionf<Space> incoming = lambert_internal::AboutNormal(
        normal, math::Vectorf<Space>(radius * math::Cos(angle),
                                     radius * math::Sin(angle),
                                     std::sqrt(1.0F - uniform.x())));
    const float cosine =
        math::Cosine(normal_, incoming) * std::copysign(1.0F, side);
    const float density = cosine * std::numbers::inv_pi_v<float>;
    if (!(density > 0.0F)) {
      return std::nullopt;
    }
    UMBRA_ENSURES(math::IsUnitLength(incoming),
                  "a direction is normalized after its sum");
    return BsdfSample<Space>{
        .incoming = incoming,
        .value = std::numbers::inv_pi_v<float> * reflectance_,
        .cosine = cosine,
        .density = sampling::SpectralDensity(
            sampling::SolidAngleDensity<Space>(density)),
    };
  }

  // The normal that the BSDF is about. See normal_.
  UMBRA_HOST_DEVICE [[nodiscard]] const math::Normalf<Space>& normal() const
      UMBRA_NONBLOCKING UMBRA_LIFETIMEBOUND {
    return normal_;
  }

 private:
  // ρ, the albedo at each wavelength of the path, within [0, 1].
  spectrum::SampledSpectrum reflectance_;
  // The surface's normal at the point. It may point to either side.
  math::Normalf<Space> normal_;
};

}  // namespace umbra::material

UMBRA_ASSUME_NONNULL_END
