// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Densities: how likely a strategy is to draw a sample. Each density is typed
// by its measure, what it is per unit of, and by its coordinate space. So two
// densities that mean different things cannot mix unseen
// (docs/adr/0068-densities-are-typed-by-their-measure.md). The code is
// single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what a
// density's measure is, how a density of one measure becomes one of another,
// and how a density changes from one space to another.
//
// Measures. A density is per unit of some size, and that size is its measure. A
// Monte Carlo estimator divides the contribution of a sample X by the density
// p(X) its strategy drew it with (see
// include/umbra/render/backend/sampler/sampler.h). A density is not a
// probability. The probability of drawing X within a small set around x is p(x)
// times the size of that set. So p is per unit of that size, and may exceed 1.
// For example, a strategy that draws points uniformly on a light of 0.5 m² has
// the density 2 per square meter everywhere on it. The measure says how the
// size of a set is measured:
//
// - Solid angle, in steradians (sr), for directions. The size of a set of
//   directions is the area it covers on the sphere of radius 1. The whole
//   sphere is 4π sr. A BSDF draws directions this way.
// - Area, in square meters, for points of a surface. A strategy samples a light
//   with a shape this way, by a point on it.
// - Wavelength, in nanometers, for the wavelengths of a path.
//
// Two numbers of two measures do not compare: 2 per steradian is neither more
// nor less than 3 per square meter. As plain floats, two such numbers would
// still add, or weigh against each other in multiple importance sampling (see
// include/umbra/render/backend/density/mis_weight.h). The image would then be
// wrong without looking so. So each measure is a type, and only ToSolidAngle
// takes a density of one measure to another.
//
// From area to solid angle. A piece of a light covers less solid angle when it
// turns away, or moves farther. Seen from a shaded point x, a small piece dA of
// a light's surface at y, of unit normal n, subtends the solid angle
//
//   dω = |cos θ| dA / d²
//
// Here d = ‖x − y‖, in meters, and θ is the angle between n and the line from y
// to x. Turned away from x, the piece shows only |cos θ| of its area. What it
// shows shrinks with the square of the distance. A strategy draws the point
// within dA exactly when it draws the direction within dω. Both events have one
// probability, p_A dA = p_ω dω, so
//
//   p_ω = p_A d² / |cos θ|
//
// For example, take a point 2 m away, on a light whose normal makes 60° with
// the line to x, drawn with p_A = 3 per m². Its density is p_ω = 3 × 2² / (1/2)
// = 24 per steradian.
//
// Where the light is seen edge on, cos θ = 0. A whole piece of the light then
// lies in one direction, and the density there is infinite. The light gives
// nothing through a piece that shows no area. The estimator agrees, since a
// contribution divided by an infinite density is 0.
//
// Spaces. A density is per square meter or per steradian of a coordinate space
// (include/umbra/base/math/spaces.h). A transform that scales changes both. The
// argument is the same as for solid angle. The set around a sample, and its
// image through the transform, hold the sample with one probability. So the
// density is divided by the factor the set grows by. That factor is the
// Jacobian of the transform at the sample. For an area it depends on the area's
// normal, and for a solid angle on its direction
// (include/umbra/base/math/transform.h owns both). ToSpace divides by it.
//
// For example, take a light sampled uniformly in its own space, and scaled by
// s. Its density in the world is s² times smaller. Without the s², an enlarged
// light renders too dark, and a shrunk one too bright.
//
// Discrete choices. A strategy chooses which light to sample, or which lobe of
// a BSDF, from a finite set. Each choice has a probability: a number within
// [0, 1], per unit of nothing. Choose light i with probability Pᵢ, then a point
// on it with density p. The point's density is then Pᵢ p. Several choices may
// lead to one sample. The sample's density is then the sum of theirs, the
// density of the mixture, Σᵢ Pᵢ pᵢ. That sum means something only when all the
// pᵢ are of one measure and space. A strategy gives its density combined this
// way. For example, take two lobes chosen with the probabilities 0.25 and 0.75,
// of densities 2 and 4 per steradian at a direction. The direction's density is
// 0.25 × 2 + 0.75 × 4 = 3.5 per steradian.
//
// Some strategies draw a single sample, which has no density at all: see
// include/umbra/render/backend/density/sampled_density.h.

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

// Solid angle, the measure of directions of `Space`, in steradians.
template <typename Space>
struct SolidAngle {};

// Area, the measure of points on a surface of `Space`, in square meters.
template <typename Space>
struct Area {};

// Wavelength, the measure of light's wavelengths, in nanometers. It has no
// space: a transform does not change a color.
struct Wavelength {};

// A density per unit of `Measure`: SolidAngle, Area or Wavelength. A density is
// never negative, and is infinite only for a light seen edge on
// (see ToSolidAngle). Densities of one measure and space add, as the lobes of a
// mixture do, and compare. Nothing else mixes, and no two densities multiply. A
// default density is 0: the density of a sample the strategy never draws.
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
  // is already times its choice's probability.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Density operator+(
      Density lhs, Density rhs) {
    return Density(lhs.value_ + rhs.value_);
  }

  // `contribution` divided by `density`: the one step of the estimator that a
  // density is for. `contribution` is one wavelength of what the sample drawn
  // with `density` carries. It is finite and not negative. A strategy draws no
  // sample where its density is 0, so `density` is not 0.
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
