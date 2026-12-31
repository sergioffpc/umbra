// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A density says how thickly random samples fall around a place: how likely a
// sample is to land there, per unit of size. This file owns what a density is,
// what an expected value is, what a solid angle is, and how a density changes
// when the same sample is seen in another measure or another space.
//
// Random draws. A render makes many of its choices at random: a point of a
// light, a direction to follow, a wavelength. Making one such choice is a draw,
// and what comes out is a sample. A way of drawing samples is called a
// strategy. No one can say where the next sample falls. But over many draws,
// the share that falls in each place settles, and that share is known. A choice
// with the probability 0.25 comes out in one draw of four, over many draws.
//
// Why a probability is not enough. A light has endlessly many points. So the
// probability of drawing exactly one of them is 0, for every point, and says
// nothing. A piece of the light does have a probability. Take a light of 0.5 m²
// whose points are drawn evenly, and a piece of it of 0.01 m². The piece is
// 1/50 of the light, so a point falls in it with the probability 0.02. A piece
// half as large has half the probability, 0.01. But the probability divided by
// the size of the piece is the same for both:
//
//   0.02 / 0.01 m² = 2 per m²        0.01 / 0.005 m² = 2 per m²
//
// That quotient is the density. It belongs to the place, not to the size of the
// piece, as long as the piece is small. Three things follow:
//
// - The density times the size of a small piece is the probability that a
//   sample falls in it.
// - A density may be above 1, as here. It is not a probability.
// - A density has a unit: it is per square meter, or per unit of whatever the
//   size is counted in.
//
// Uneven draws. The density need not be the same everywhere. Here a strategy
// draws a number from 0 to 1, three times as often in the right half as in the
// left half:
//
//   density
//   1.5 ┤        ████████
//   1.0 ┤        ████████
//   0.5 ┤████████████████
//       └────────┬───────▶
//       0       0.5      1
//
// The left half has the probability 0.5 × 0.5 = 0.25, and the right half has
// 1.5 × 0.5 = 0.75. They add up to 1, since every sample falls somewhere.
//
// What a density is for. A render uses samples to find a sum over all the
// places (include/umbra/render/backend/sampler/sampler.h). Let a place in the
// left half above hold the value 2, and one in the right half the value 3. The
// sum over the range, each value times the width of its half, is
// 2 × 0.5 + 3 × 0.5 = 2.5. Now draw samples with the uneven density. A quarter
// of them give 2 and three quarters give 3, so their mean goes to
// 0.25 × 2 + 0.75 × 3 = 2.75, which is wrong. The right half counts too often.
// So divide each value by the density of its sample. The samples on the left
// give 2/0.5 = 4, and those on the right 3/1.5 = 2. Their mean goes to
// 0.25 × 4 + 0.75 × 2 = 2.5, which is right.
//
// Expected value. That number, the mean to which many draws come closer and
// closer, is the expected value of what a draw gives. To compute it, multiply
// each result by its probability, and add up the products, as above. A single
// draw gave 4 or 2 there, and never 2.5. An expected value is what the draws
// give on average, not what one draw gives.
//
// Measures. What the density is per unit of is its measure. umbra draws three
// kinds of things, and each has its own measure:
//
// - Area, in square meters, for the points of a surface. A strategy samples a
//   light with a shape this way, by a point on it.
// - Solid angle, in steradians (sr), for directions. A strategy that draws
//   where a path goes on after a surface works this way.
// - Wavelength, in nanometers, for the wavelengths of a path.
//
// Solid angle. A solid angle is how much of all directions a thing covers, seen
// from a point. To measure it, put a sphere of radius 1 around the point, and
// draw a line from the point to every part of the thing. The lines cross the
// sphere in a patch, and the area of the patch is the solid angle:
//
//    sphere of
//     radius 1               ╱│
//      ╭─────╮          ╱     │
//     │       ▐    ╱          │
//     │   x ●─▐───────────────│ light
//     │       ▐    ╲          │
//      ╰─────╯          ╲     │
//           patch            ╲│
//
// The unit is the steradian. A sphere of radius 1 has the area 4π, so all
// directions together are 4π sr, about 12.6. From the center of a cube, each of
// its 6 faces covers a sixth of that, about 2.1 sr. A sheet of 1 m² that faces
// the point from 10 m away covers about 0.01 sr. A large thing far away and a
// small thing near by may cover the same solid angle.
//
// Why the measure is a type. Two densities of two measures do not compare: 2
// per steradian is neither more nor less than 3 per square meter. As plain
// floats they would still add, or weigh against each other in multiple
// importance sampling, which compares the densities of two strategies
// (include/umbra/render/backend/density/mis_weight.h). The image would then be
// wrong without looking so. So each measure is a type, and each coordinate
// space too (docs/adr/0068-densities-are-typed-by-their-measure.md). Mixing two
// does not compile, and only ToSolidAngle takes a density of one measure to
// another.
//
// From area to solid angle. Drawing a point on a light also draws a direction,
// the one from the shaded point x to it. So the same draw has a density per
// square meter of the light, and one per steradian around x. To go from one to
// the other, ask how much solid angle a small piece of the light covers from x:
//
// - A piece that is turned away shows less of itself. It shows |cos θ| of its
//   area, where θ is the angle between its normal and the line to x
//   (include/umbra/base/math/direction.h explains the cosine).
// - A piece that is twice as far away looks half as wide and half as high. So
//   it covers a quarter of the solid angle: its area is divided by the square
//   of the distance d, in meters.
//
//   solid angle of the piece = |cos θ| × area of the piece / d²
//
// The point falls in the piece exactly when the direction falls in that solid
// angle, so both have one probability. For example, points are drawn with the
// density 3 per m², and x is 2 m from the light, at 60° to its normal. The
// cosine of 60° is 1/2. A piece of 0.0001 m² has the probability
// 3 × 0.0001 = 0.0003. It covers 1/2 × 0.0001 / 2² = 0.0000125 sr. So the
// density is 0.0003 / 0.0000125 = 24 per steradian. The size of the piece
// cancels out. With p_A the density per square meter and p_ω the one per
// steradian, that is
//
//   p_ω = p_A d² / |cos θ|
//
// Where the light is seen edge on, cos θ is 0. A whole piece of the light then
// lies in one direction, and the density there is infinite. Such a piece shows
// no area, so it gives no light. The estimate agrees, since a number divided by
// an infinite density is 0.
//
// Spaces. A density is per square meter or per steradian of one coordinate
// space (include/umbra/base/math/spaces.h), such as the light's own or the
// world. A transform that scales changes it. A light of 1 m² in its own space,
// drawn evenly, has the density 1 per m². Scaled by 2, it covers 4 m² of the
// world, with the same samples on it, so its density there is 1/4 per m².
// Forgetting that division makes an enlarged light too dark, and a shrunk one
// too bright.
//
// So ToSpace divides a density by the factor that a small piece at the sample
// grows by. That factor is called the Jacobian of the transform. For an area it
// depends on the way the area faces, and for a solid angle on its direction
// (include/umbra/base/math/transform.h owns both).
//
// Choices before the draw. A strategy often chooses from a finite set first:
// which light to sample, or which lobe of a surface. A lobe is a bundle of
// directions into which the surface sends much of its light. Such a choice has
// a probability (include/umbra/render/backend/density/discrete_choice.h). If
// light i is chosen with the probability Pᵢ, and then a point of it is drawn
// with the density p, the point has the density Pᵢ p.
//
// Several choices may lead to one sample. Its density is then the sum over
// those choices. This is called a mixture. For example, two lobes are chosen
// with the probabilities 0.25 and 0.75, and draw a direction with the densities
// 2 and 4 per steradian. The direction has the density
//
//   0.25 × 2 + 0.75 × 4 = 3.5 per steradian
//
// In general it is Σᵢ Pᵢ pᵢ, and the sum has a meaning only when all the pᵢ are
// of one measure and one space. A strategy gives its density combined this way.
//
// A strategy that can draw one sample only has no density at all
// (include/umbra/render/backend/density/sampled_density.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <cmath>
#include <compare>
#include <limits>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::density {

// Solid angle, the measure of directions of `Space`, in steradians. See the
// file's description.
template <typename Space>
struct SolidAngle {};

// Area, the measure of points on a surface of `Space`, in square meters.
template <typename Space>
struct Area {};

// Wavelength, the measure of light's wavelengths, in nanometers. It has no
// space: a transform does not change a color.
struct Wavelength {};

// A density per unit of `Measure`: SolidAngle, Area or Wavelength. A density is
// never negative, and is infinite only where ToSolidAngle says so. Densities of
// one measure and space compare, and add, as those of a mixture do. Nothing
// else mixes, and no two densities multiply. A default density is 0: the
// density of a sample the strategy never draws.
template <typename Measure>
class Density {
 public:
  constexpr Density() = default;

  // The density `value`, per unit of `Measure`. A number that a sampling
  // routine computes becomes a density here, and nowhere implicitly. A negative
  // number or a NaN aborts a debug build.
  UMBRA_HOST_DEVICE constexpr explicit Density(float value) : value_(value) {
    // Laid out as its float, so that a GPU reads it as the host wrote it.
    static_assert(sizeof(Density) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<Density>);
    UMBRA_EXPECTS(value >= 0.0F, "a density is never negative, nor NaN");
  }

  // The raw number, per unit of `Measure`.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Value() const {
    return value_;
  }

  // The density of a sample that either of two choices may draw. Each density
  // is already multiplied by the probability of its choice.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Density operator+(
      Density lhs, Density rhs) {
    return Density(lhs.value_ + rhs.value_);
  }

  // `contribution` divided by `density`: what the sample adds to the estimate,
  // and the one use a density has. `contribution` is what the sample drawn with
  // `density` carries, at one wavelength. It is finite and not negative. A
  // strategy draws no sample where its density is 0, so `density` is not 0.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr float operator/(
      float contribution, Density density) {
    UMBRA_EXPECTS(contribution >= 0.0F &&
                      contribution <= std::numeric_limits<float>::max(),
                  "the light a sample carries is finite, and never negative");
    UMBRA_EXPECTS(density.value_ > 0.0F,
                  "a strategy draws no sample where its density is 0");
    return contribution / density.value_;
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Density lhs, Density rhs) = default;

  // Ordered as their numbers are.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Density lhs, Density rhs) = default;

 private:
  // The number, per unit of `Measure`.
  float value_{};
};

// A density of directions of `Space`, per steradian.
template <typename Space>
using SolidAngleDensity = Density<SolidAngle<Space>>;

// A density of points on a surface of `Space`, per square meter.
template <typename Space>
using AreaDensity = Density<Area<Space>>;

// A density of wavelengths, per nanometer.
using WavelengthDensity = Density<Wavelength>;

// The probability of a discrete choice, of a light or of a lobe: a number
// within [0, 1], per unit of nothing. A default one is 0: a choice never
// made.
class Probability {
 public:
  constexpr Probability() = default;

  // The probability `value`, within [0, 1]. A debug build aborts otherwise.
  UMBRA_HOST_DEVICE constexpr explicit Probability(float value)
      : value_(value) {
    // Laid out as its float, so that a GPU reads it as the host wrote it.
    static_assert(sizeof(Probability) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<Probability>);
    UMBRA_EXPECTS(base::math::IsWithinUnit(value),
                  "a probability lies within [0, 1]");
  }

  // The raw number.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Value() const {
    return value_;
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Probability lhs, Probability rhs) = default;

  // Ordered as their numbers are.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Probability lhs, Probability rhs) = default;

 private:
  // The number, within [0, 1].
  float value_{};
};

// The density of a sample drawn with `density`, once a choice made with
// `probability` has led to it. A choice never made draws nothing, so its
// density is 0, even where `density` is infinite. The product of 0 and an
// infinity would be a NaN.
template <typename Measure>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Density<Measure> operator*(
    Probability probability, Density<Measure> density) UMBRA_NONBLOCKING {
  return probability.Value() > 0.0F
             ? Density<Measure>(probability.Value() * density.Value())
             : Density<Measure>();
}

// The density per unit solid angle, at `shaded`, of the direction to
// `on_light`: p_A d² / |cos θ|. `on_light` is a point of a light, drawn with
// `density` per unit area. The light's normal there is `light_normal`. The
// result is infinite where the light is seen edge on, and where the two points
// are one. `density` and the points are finite. An infinite point, or a NaN,
// would pass for a light seen edge on.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SolidAngleDensity<Space> ToSolidAngle(
    AreaDensity<Space> density, const base::math::Pointf<Space>& shaded,
    const base::math::Pointf<Space>& on_light,
    const base::math::Normalf<Space>& light_normal) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsFinite(density.Value()),
                "only a density per unit solid angle is infinite");
  UMBRA_EXPECTS(base::math::IsFinite(shaded) && base::math::IsFinite(on_light),
                "a ray meets a surface, and a light is sampled, at a point");
  // The direction between two points that are one is 0, and so is its cosine.
  const base::math::Normalization<Space, float> to_light =
      base::math::Normalized(on_light - shaded);
  const float cosine =
      std::fabs(base::math::Cosine(to_light.direction, light_normal));
  return SolidAngleDensity<Space>(cosine > 0.0F
                                      ? density.Value() * to_light.length *
                                            to_light.length / cosine
                                      : std::numeric_limits<float>::infinity());
}

// `density` in the space `transform` gives: divided by the factor that an area
// of normal `normal` grows by. `density` is per unit area, at a point where the
// surface's normal is `normal`. `transform` has an inverse.
template <typename From, typename To>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr AreaDensity<To> ToSpace(
    AreaDensity<From> density, const base::math::Normalf<From>& normal,
    const base::math::Transformf<From, To>& transform) UMBRA_NONBLOCKING {
  const float scale = base::math::AreaScale(transform, normal);
  UMBRA_EXPECTS(scale > 0.0F && base::math::IsFinite(scale),
                "a transform with an inverse flattens no area");
  return AreaDensity<To>(density.Value() / scale);
}

// `density` in the space `transform` gives: divided by the factor that a solid
// angle about `direction` grows by. `density` is per unit solid angle, at
// `direction`. `transform` has an inverse.
template <typename From, typename To>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SolidAngleDensity<To> ToSpace(
    SolidAngleDensity<From> density,
    const base::math::Directionf<From>& direction,
    const base::math::Transformf<From, To>& transform) UMBRA_NONBLOCKING {
  const float scale = base::math::SteradianScale(transform, direction);
  UMBRA_EXPECTS(scale > 0.0F && base::math::IsFinite(scale),
                "a transform with an inverse flattens no solid angle");
  return SolidAngleDensity<To>(density.Value() / scale);
}

}  // namespace umbra::render::backend::density

UMBRA_ASSUME_NONNULL_END
