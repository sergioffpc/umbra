// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lambert's BSDF: how a matte surface scatters light, and how a path draws its
// next direction there. This file owns what a matte surface is. It is the BSDF
// of the fallback material. Every device shades every surface with it, in the
// base color of the surface's material.
//
// Matte surfaces. Chalk, plaster and paper are matte: they have no shine. Light
// that arrives from one side leaves evenly to all sides, so the surface looks
// equally bright wherever one stands:
//
//   light arrives                   light leaves
//
//     ╲                             ╲    │    ╱
//       ╲                            ╲   │   ╱
//         ╲                           ╲  │  ╱
//           ╲                          ╲ │ ╱
//   ──────────●──────────         ───────●───────
//
// The BSDF. A BSDF f(ωᵢ, ωₒ) says how much of the light that arrives from the
// direction ωᵢ a surface sends toward the direction ωₒ
// (include/umbra/render/frontend/delegate/material.h). A matte surface treats
// all directions alike, so its f is one number.
//
// The albedo sets that number. The albedo ρ is the share of the arriving light
// that the surface sends back, from 0 for black to 1 for a perfect white. All
// the light that leaves, added up over all directions, has to come to ρ. The
// sum takes three steps:
//
// 1. The directions above a surface form a hemisphere: half of a sphere of
//    radius 1. All of them together cover 2π steradians, the unit in which
//    directions are measured (include/umbra/render/backend/density/density.h).
// 2. A direction near the surface carries less light than one straight up.
//    Seen from a slant, a piece of the surface looks narrower, by the cosine
//    of the angle θ from the normal (include/umbra/base/math/direction.h). It
//    sends less light that way by the same factor. The piece looks smaller and
//    sends less, in equal measure, so it looks as bright as before.
// 3. The cosine of a direction is its height on the hemisphere: 1 at the top,
//    and 0 at the rim. Cut the hemisphere into flat rings of equal height, and
//    all have the same area. So every height counts alike, and the average
//    height is ½. The sum is f · 2π · ½ = π f.
//
// Since π f has to be ρ, f is ρ divided by π:
//
//   f = ρ / π   when ωᵢ and ωₒ are on the same side of the surface
//   f = 0       when they are not, since no light goes through
//
// For example, the fallback material sends back 18% of the light. Its f is
// 0.18 / π = 0.057 per steradian.
//
// ρ is the base color of the surface's material
// (include/umbra/render/backend/material/base_color.h), taken at each of the
// path's four wavelengths. Both sides of a surface reflect alike.
//
// Lambert's f has the two properties that every BSDF of a reflection needs:
//
// - Reciprocity: swapping ωᵢ and ωₒ changes nothing. Light that goes one way
//   could go back the same way, and would lose as much.
// - Energy conservation: the surface never sends back more light than it
//   receives, as long as ρ is at most 1.
//
// Drawing a direction. A path that leaves the surface draws ωᵢ, the direction
// it goes on along. include/umbra/render/backend/material/bsdf_sample.h
// explains why the density of the draw should follow f times the cosine of θᵢ,
// the angle between ωᵢ and the normal. Here f is one number, so the density
// follows the cosine alone. The path draws many directions near the normal, and
// few near the surface, all on the side of ωₒ. The cosine adds up to π over the
// hemisphere, as above, and a density has to add up to 1. So the density is
//
//   p(ωᵢ) = cos θᵢ / π   per steradian
//
// It is the same at every wavelength. A path multiplies its light by
// f cos θᵢ / p. The cosine and the π cancel, and leave ρ, whichever direction
// was drawn. So the choice of direction adds no noise of its own. For example,
// with ρ = 0.5:
//
//   θᵢ      f cos θᵢ    p        f cos θᵢ / p
//   0°      0.159       0.318    0.5
//   60°     0.080       0.159    0.5
//
// Malley's method. This is how the code draws directions of that density. It
// draws a point of a flat disk of radius 1, evenly, and lifts it straight up
// onto the hemisphere that stands on the disk. Seen from the side:
//
//                  normal
//                    ▲
//                · · │ · ·
//             ·      │      ●          the lifted point: the end of ωᵢ
//          ·         │     ╱┆  ·
//        ·           │    ╱ ┆    ·
//       ·            │   ╱  ┆     ·    its height is cos θᵢ
//       ·            │ ╱    ┆     ·
//      ·             │╱     ┆      ·
//      ──────────────┴──────●───────   the point of the disk
//                    ├──────┤
//                       r
//
// The lift gives the cosine. A small patch of the hemisphere at the angle θ
// from the top leans by θ. From straight above, it covers only cos θ of its
// area on the disk. So it catches cos θ times as many points as a patch of the
// same size at the top does.
//
// The code starts from two numbers, u and v, each drawn evenly from [0, 1]:
//
// 1. The distance from the disk's center is r = √u. It is not u itself, which
//    would crowd the points at the center. The part of the disk within ½ of
//    the center has only ¼ of the area, so it should get only ¼ of the points.
//    The root does that: √u is below ½ when u is below ¼.
// 2. The angle around the center is φ = 2π v, anywhere on the full turn.
// 3. The height comes from Pythagoras. The lifted point is 1 from the center,
//    so its height is √(1 − r²) = √(1 − u). That height is cos θᵢ.
// 4. The direction is (r cos φ, r sin φ, √(1 − u)), about an axis +Z.
//    base::math::AboutAxis turns +Z to the normal, on the side of ωₒ
//    (include/umbra/base/math/direction.h).
//
// For example, u = 0.25 and v = 0.25 give r = 0.5 and φ = 90°. The direction is
// (0, 0.5, 0.87), which is 30° from the normal.
//
// The code is single-source (include/umbra/base/core/single_source.h). It runs
// on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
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

  // f(ωᵢ, ωₒ) per steradian, at each wavelength. `incoming` is ωᵢ, and points
  // to where the light comes from. `outgoing` is ωₒ, and points to where the
  // light goes. Both point away from the surface.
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

  // Draws a direction for `outgoing` by Malley's method, as the file's
  // description says. `uniform` holds u and v, each within [0, 1]. Sample
  // returns none when `outgoing` lies along the surface, since it is then on
  // neither side. It also returns none when rounding lays the drawn direction
  // along the surface.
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

  // Whether the BSDF has a delta lobe, which sends light from one direction
  // only. Lambert's has none: it sends light from every direction above the
  // surface.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr bool HasDeltaLobe()
      UMBRA_NONBLOCKING {
    return false;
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
