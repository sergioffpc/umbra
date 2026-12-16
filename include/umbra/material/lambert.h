// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The BSDF of the fallback material: Lambert's, an ideally matte surface.
// Single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). src/delegate/material.h
// owns what a BSDF and an albedo are.
//
// A matte surface, such as chalk or plaster, looks equally bright from every
// side. It scatters the light it receives evenly over all directions.
//
// A BSDF f(ωᵢ, ωₒ) says how much of the light arriving along ωᵢ a surface sends
// along ωₒ. For a matte surface f is one number, whatever the directions. The
// albedo ρ, the part of the light the surface sends back, gives that number.
// The light sent back adds up over the hemisphere to ∫ f cos θₒ dωₒ = π f, and
// that must be ρ. So
//
//   f = ρ / π   when ωᵢ and ωₒ are on the same side of the surface
//   f = 0       when they are not, since no light goes through
//
// The fallback material sends back 18% of the light, so its f is 0.057 per
// steradian.
//
// ρ is the base color of the surface's material (include/umbra/material/
// base_color.h), taken at each wavelength of the path. Two properties hold, as
// they must for any BSDF. Swapping ωᵢ and ωₒ changes nothing: light travels the
// same in reverse. And the surface never sends back more than it receives, as
// long as ρ is at most 1. Both sides of a surface reflect alike.

#pragma once

#include <array>
#include <numbers>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/direction.h"
#include "umbra/math/scalar.h"
#include "umbra/math/values.h"
#include "umbra/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::material {

// Lambert's BSDF about the normal of one point, over the coordinate space
// `Space`.
template <typename Space>
class Lambert {
 public:
  // The BSDF of a surface of albedo `reflectance`, within [0, 1] at each
  // wavelength. `normal` may point to either side of the surface.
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

  // f(ωᵢ, ωₒ), per steradian, at each wavelength. `incoming` points to where
  // the light comes from, and `outgoing` to where it goes.
  UMBRA_HOST_DEVICE [[nodiscard]] spectrum::SampledSpectrum operator()(
      const math::Directionf<Space>& incoming,
      const math::Directionf<Space>& outgoing) const UMBRA_NONBLOCKING {
    const bool reflected =
        math::Cosine(normal_, incoming) * math::Cosine(normal_, outgoing) >
        0.0F;
    return reflected ? std::numbers::inv_pi_v<float> * reflectance_
                     : spectrum::SampledSpectrum();
  }

  // The normal it is about.
  UMBRA_HOST_DEVICE [[nodiscard]] const math::Normalf<Space>& normal() const
      UMBRA_NONBLOCKING UMBRA_LIFETIMEBOUND {
    return normal_;
  }

 private:
  // ρ.
  spectrum::SampledSpectrum reflectance_;
  // See normal().
  math::Normalf<Space> normal_;
};

}  // namespace umbra::material

UMBRA_ASSUME_NONNULL_END
