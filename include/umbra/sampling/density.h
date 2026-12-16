// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Densities: how likely a strategy is to draw a sample, typed by what they
// are per unit of and by their coordinate space, so that two densities that
// mean different things do not mix unseen
// (docs/adr/0068-densities-are-typed-by-their-measure.md). Single-source,
// and never allocating (docs/adr/0003-no-allocations-on-the-hot-path.md).
// This file owns what the measure of a density is, how one becomes
// another's, and how a density changes from one space to another.
//
// Measures. A Monte Carlo estimator divides the contribution of a sample X
// by the density p(X) it was drawn with (see
// include/umbra/sampling/sampler.h). A density is not a probability: the
// probability of drawing X within a small set around x is p(x) times the size
// of that set, so p is per unit of that size, and may exceed 1. How a set's
// size is measured is the density's measure:
//
//   - Solid angle, in steradians (sr), for directions: the size of a set of
//     directions is the area it covers on the sphere of radius 1, of which
//     the whole has 4π. A BSDF draws directions so.
//   - Area, in square meters, for points of a surface. A light with a shape
//     is sampled so, by a point on it.
//   - Wavelength, in nanometers, for the wavelengths of a path.
//
// Two numbers of two measures do not compare: 2 per steradian is neither
// more nor less than 3 per square meter. Added, or weighed against each
// other by multiple importance sampling (see
// include/umbra/sampling/mis_weight.h), they compile as floats and render an
// image that is wrong without looking so. So each measure is a type, and
// only ToSolidAngle takes one to another.
//
// From area to solid angle. Seen from a shaded point x, a small piece dA of
// a light's surface at y, of unit normal n, subtends the solid angle
//
//   dω = |cos θ| dA / d²
//
// with d = ‖x − y‖, in meters, and θ the angle between n and the line from y
// to x: turned away from x, the piece shows only |cos θ| of its area, and
// what it shows shrinks with the square of the distance. A strategy draws
// the point within dA exactly when it draws the direction within dω, with
// one probability, p_A dA = p_ω dω, so
//
//   p_ω = p_A d² / |cos θ|
//
// Where the light is seen edge on, cos θ = 0: a whole piece of it lies in
// one direction, and the density there is infinite. The light gives
// nothing through a piece that shows no area, and the estimator agrees,
// since a contribution divided by an infinite density is 0.
//
// Spaces. A density is per square meter or per steradian of a coordinate
// space (include/umbra/math/spaces.h), and a transform that scales changes
// both. The argument is the same: the set around a sample and its image hold
// the sample with one probability, so the density is divided by the factor
// the set grows by, the Jacobian of the transform at that sample, which for
// an area depends on its normal and for a solid angle on its direction
// (include/umbra/math/transform.h owns both). ToSpace divides by it. A light
// sampled uniformly in its own space and scaled by s has a density s²
// times smaller in the world; without the s², an enlarged light renders too
// dark, and a shrunk one too bright.
//
// Discrete choices. Which light to sample, or which lobe of a BSDF, is drawn
// from a finite set, by a probability: a number within [0, 1], per unit of
// nothing. Choosing light i with probability Pᵢ and then a point on it with
// density p gives the point the density Pᵢ p, and a sample that several
// choices could have drawn has the sum of theirs, the density of the
// mixture, Σᵢ Pᵢ pᵢ, which only means something when all the pᵢ are of one
// measure and space. A strategy gives its density so combined.
//
// Some strategies draw a single sample, which has no density at all: see
// include/umbra/sampling/sampled_density.h.

#pragma once

#include <cmath>
#include <compare>
#include <limits>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/direction.h"
#include "umbra/math/scalar.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::sampling {

// Solid angle, the measure of directions of `Space`, in steradians.
template <typename Space>
struct SolidAngle {};

// Area, the measure of points on a surface of `Space`, in square meters.
template <typename Space>
struct Area {};

// Wavelength, the measure of light's wavelengths, in nanometers. It has no
// space: a transform does not change a color.
struct Wavelength {};

// A density per unit of `Measure`, SolidAngle, Area or Wavelength: never
// negative, and infinite only for a light seen edge on (see ToSolidAngle).
// Densities of one measure and space add, as the lobes of a mixture, and
// compare; nothing else mixes, and no two multiply. A default density is 0:
// a sample the strategy never draws.
template <typename Measure>
class Density {
 public:
  constexpr Density() = default;

  // The density of `value` per unit of `Measure`: what a sampling routine
  // computes becomes a density here, and nowhere implicitly. A negative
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

  // The density of a sample that either of two choices may draw, each
  // already times its probability.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Density operator+(
      Density lhs, Density rhs) {
    return Density(lhs.value_ + rhs.value_);
  }

  // `contribution`, one wavelength of what the sample drawn with `density`
  // carries, finite and not negative, divided by it: the one step of the
  // estimator a density is for. A strategy draws no sample where its density
  // is 0, so it is not.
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

  // The probability `value`, within [0, 1]; a debug build aborts otherwise.
  UMBRA_HOST_DEVICE constexpr explicit Probability(float value)
      : value_(value) {
    // Laid out as its float, so that a GPU reads it as the host wrote it.
    static_assert(sizeof(Probability) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<Probability>);
    UMBRA_EXPECTS(math::IsWithinUnit(value),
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

// The density of a sample drawn with `density` once a choice made with
// `probability` has led to it. A choice never made draws nothing, so its
// density is 0 even where `density` is infinite, whose product with 0 would
// be a NaN.
template <typename Measure>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Density<Measure> operator*(
    Probability probability, Density<Measure> density) UMBRA_NONBLOCKING {
  return probability.Value() > 0.0F
             ? Density<Measure>(probability.Value() * density.Value())
             : Density<Measure>();
}

// The density per unit solid angle, at `shaded`, of the direction to
// `on_light`, a point of a light drawn with `density` per unit area where the
// light's normal is `light_normal`: p_A d² / |cos θ|. Infinite where the
// light is seen edge on, and where the two points are one. `density` and the
// points are finite: an infinite point, or a NaN, would pass for a light
// seen edge on.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SolidAngleDensity<Space> ToSolidAngle(
    AreaDensity<Space> density, const math::Pointf<Space>& shaded,
    const math::Pointf<Space>& on_light,
    const math::Normalf<Space>& light_normal) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(math::IsFinite(density.Value()),
                "only a density per unit solid angle is infinite");
  UMBRA_EXPECTS(math::IsFinite(shaded) && math::IsFinite(on_light),
                "a ray meets a surface, and a light is sampled, at a point");
  // The direction between two points that are one is 0, and so is its cosine.
  const math::Normalization<Space, float> to_light =
      math::Normalized(on_light - shaded);
  const float cosine =
      std::fabs(math::Cosine(to_light.direction, light_normal));
  return SolidAngleDensity<Space>(cosine > 0.0F
                                      ? density.Value() * to_light.length *
                                            to_light.length / cosine
                                      : std::numeric_limits<float>::infinity());
}

// `density`, per unit area at a point where the surface's normal is
// `normal`, in the space `transform` gives: divided by the factor an area
// of that normal grows by. `transform` has an inverse.
template <typename From, typename To>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr AreaDensity<To> ToSpace(
    AreaDensity<From> density, const math::Normalf<From>& normal,
    const math::Transformf<From, To>& transform) UMBRA_NONBLOCKING {
  const float scale = math::AreaScale(transform, normal);
  UMBRA_EXPECTS(scale > 0.0F && math::IsFinite(scale),
                "a transform with an inverse flattens no area");
  return AreaDensity<To>(density.Value() / scale);
}

// `density`, per unit solid angle at `direction`, in the space `transform`
// gives: divided by the factor a solid angle about that direction grows by.
// `transform` has an inverse.
template <typename From, typename To>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SolidAngleDensity<To> ToSpace(
    SolidAngleDensity<From> density, const math::Directionf<From>& direction,
    const math::Transformf<From, To>& transform) UMBRA_NONBLOCKING {
  const float scale = math::SteradianScale(transform, direction);
  UMBRA_EXPECTS(scale > 0.0F && math::IsFinite(scale),
                "a transform with an inverse flattens no solid angle");
  return SolidAngleDensity<To>(density.Value() / scale);
}

}  // namespace umbra::sampling

UMBRA_ASSUME_NONNULL_END
