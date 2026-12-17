// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One light sample: a point drawn on one of the lights, for a point of a
// surface that the lights shine on. The code is single-source and on the hot
// path, and never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Why sample the lights. A surface shows the light that reaches it, added up
// over every direction it arrives from
// (include/umbra/integrator/direct_light.h). A renderer estimates that sum
// from a few directions drawn at random. Directions drawn blindly rarely meet
// a small light. The image is then mostly black, with bright specks. A point
// drawn on a light gives a direction that reaches the light.
//
// One sample draws one light:
//
// 1. The sample chooses emitter i with probability Pᵢ, in proportion to the
//    emitter's power (include/umbra/light/emitter.h).
// 2. The sample draws a point on that emitter, uniform over its area Aᵢ.
//
// The estimate divides by the density of what is drawn. A density says how
// likely a sample is, per unit of area or of solid angle
// (include/umbra/sampling/density.h). Each step changes the density:
//
//   1/Aᵢ           per square meter, in the light's own space
//   × Pᵢ           the choice of the emitter
//   ÷ scale        per square meter in the world; the scale is how much the
//                  light's transform grows a small piece there
//   × d² / cos θ   per steradian, seen from the surface at distance d; θ is
//                  the angle between the light's normal and the direction
//
// For example, an unscaled rect of 2 m² is chosen half of the time. It faces a
// point 3 m away. The density is 1/2 · 1/2 · 9 = 2.25 per steradian.
//
// The density returned includes the choice, so an estimator divides by it and
// by nothing else (docs/adr/0068-densities-are-typed-by-their-measure.md). Each
// sample sees one light, and the mean of many samples holds them all.
//
// Samples that give nothing. A point may face away from the surface, or lie
// outside the light's cone. Its radiance is 0, and it needs no shadow ray. In
// three cases the sample has no finite density either:
//
// - the light is seen edge on;
// - the light's transform flattens it to nothing;
// - the light touches the surface at the shaded point.
//
// SampleLight then returns a radiance of 0 and an infinite density. The
// estimate is 0, and never a NaN.
//
// Sources:
// - Peter Shirley, Changyaw Wang and Kurt Zimmerman, "Monte Carlo Techniques
//   for Direct Lighting Calculations", ACM Transactions on Graphics 15(1),
//   1996, doi:10.1145/226150.226151. Sampling lights by area, and one light
//   among many by its share of the light.

#pragma once

#include <cstdint>
#include <limits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/light/emitter.h"
#include "umbra/light/shape_sampling.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/discrete_choice.h"
#include "umbra/sampling/sampled_density.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::light {

// The uniform numbers a sample of the lights takes, each within [0, 1].
struct LightUniforms {
  // The one that chooses the emitter.
  float choice = 0.0F;
  // The two that place the point on it.
  math::Point2f<math::UnitSquare> point;
};

// Where and when a light is sampled from.
struct LitPoint {
  // The shaded point, in the world.
  math::Pointf<math::World> point;
  // The time of the path, from 0 when the shutter opens to 1 when it closes.
  float time = 0.0F;
};

// A point drawn on one of the lights, as the shaded point sees it.
struct LightSample {
  // The emitter it lies on, by its index in the table.
  std::uint32_t emitter = 0;
  // The point, in the world.
  math::Pointf<math::World> point;
  // The normal there, of the side the light emits from.
  math::Normalf<math::World> normal;
  // From the shaded point to it.
  math::Directionf<math::World> direction;
  // The radiance the light sends from it to the shaded point, if nothing
  // stands between them. It is finite, and 0 where the light sends nothing.
  spectrum::SampledSpectrum radiance;
  // The density of `direction`, with the choice of the emitter included. It is
  // the same at every wavelength. It is infinite where the light has no finite
  // density (see the file's description).
  sampling::SampledDensity<sampling::SolidAngleDensity<math::World>> density;
};

namespace light_sampling_internal {

// Returns the sample of an emitter that has no finite density. The sample has
// no radiance and an infinite density. No caller reads its point, its normal or
// its direction.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightSample Nothing(
    std::uint32_t emitter) UMBRA_NONBLOCKING {
  const math::Vectorf<math::World> upward(0.0F, 0.0F, 1.0F);
  return {
      .emitter = emitter,
      .point = {},
      .normal = math::Normalf<math::World>::Along(upward),
      .direction = math::Directionf<math::World>::FromUnit(upward),
      .radiance = {},
      .density =
          sampling::SpectralDensity(sampling::SolidAngleDensity<math::World>(
              std::numeric_limits<float>::infinity())),
  };
}

// A point drawn on a light, in the world.
struct PlacedSample {
  // The point.
  math::Pointf<math::World> point;
  // The normal there, of the side the light emits from.
  math::Normalf<math::World> normal;
  // Its density as seen from the shaded point. It is infinite or 0 where the
  // light has no finite density.
  sampling::SolidAngleDensity<math::World> density;
};

// Returns where `on_shape` lies once `to_world` places the light, as seen from
// `from`. `drawn` is the density of `on_shape`, with the choice included.
UMBRA_HOST_DEVICE [[nodiscard]] inline PlacedSample PlaceSample(
    const ShapeSample& on_shape, sampling::AreaDensity<math::Light> drawn,
    const Placement& to_world,
    const math::Pointf<math::World>& from) UMBRA_NONBLOCKING {
  const math::Pointf<math::World> point = to_world(on_shape.point);
  const math::Normalf<math::World> normal =
      EmittingSide(to_world, on_shape.normal);
  return {
      .point = point,
      .normal = normal,
      .density = sampling::ToSolidAngle(
          sampling::ToSpace(drawn, on_shape.normal, to_world), from, point,
          normal),
  };
}

}  // namespace light_sampling_internal

// Returns a point drawn at `uniforms` on one of the emitters of `table`, for
// the point `lit`. The sample holds the light that the emitter sends there at
// `wavelengths`. At least one emitter of `table` has power, so the table's
// running sums are not empty.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightSample SampleLight(
    const EmitterTable& table, const LitPoint& lit,
    const spectrum::PathWavelengths& wavelengths, const LightUniforms& uniforms,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(math::IsFinite(lit.point), "a ray meets a surface at a point");
  const sampling::Choice choice =
      sampling::Choose(table.cumulative, uniforms.choice);
  const Emitter& emitter = EmitterAt(table, choice.index);
  const Placement to_world = PlacementAt(table, emitter, lit.time);
  const ShapeSample on_shape = SampleShape(emitter.shape, uniforms.point);
  const sampling::AreaDensity<math::Light> drawn =
      choice.probability * on_shape.density;
  const float scale = math::AreaScale(to_world, on_shape.normal);
  // The transform flattens the light, or shrinks it until its density
  // overflows.
  if (!(scale > 0.0F) || !math::IsFinite(drawn.Value() / scale)) {
    return light_sampling_internal::Nothing(choice.index);
  }
  const auto [point, normal, density] = light_sampling_internal::PlaceSample(
      on_shape, drawn, to_world, lit.point);
  // The light is seen edge on, or it lies so near the shaded point that the
  // square of the distance rounds to 0.
  if (!math::IsFinite(density.Value()) ||
      density == sampling::SolidAngleDensity<math::World>()) {
    return light_sampling_internal::Nothing(choice.index);
  }
  const math::Directionf<math::World> direction =
      math::Normalized(point - lit.point).direction;
  UMBRA_ENSURES(math::IsUnitLength(direction),
                "the density of a point at no distance is infinite");
  return {
      .emitter = choice.index,
      .point = point,
      .normal = normal,
      .direction = direction,
      .radiance = RadianceOf(emitter, to_world,
                             {.normal = normal, .toward = -direction},
                             wavelengths, tables),
      .density = sampling::SpectralDensity(density),
  };
}

// Returns the density per steradian with which SampleLight draws `point` of
// the emitter `emitter` of `table`, for `lit`. The density includes the choice
// of the emitter. A ray from `lit` met the emitter at `point`. Multiple
// importance sampling weighs that ray against this density
// (include/umbra/sampling/mis_weight.h). The density is 0 for an emitter that
// is never chosen, or that its transform flattens. It is infinite where the
// light is seen edge on.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampling::SpectralDensity<
    sampling::SolidAngleDensity<math::World>>
DensityOf(const EmitterTable& table, const LitPoint& lit, std::uint32_t emitter,
          const math::Pointf<math::World>& point) UMBRA_NONBLOCKING {
  using Density = sampling::SolidAngleDensity<math::World>;
  UMBRA_EXPECTS(math::IsFinite(lit.point) && math::IsFinite(point),
                "a ray meets a surface, and a light, at a point");
  const sampling::Probability probability =
      sampling::ProbabilityOf(table.cumulative, emitter);
  const Emitter& chosen = EmitterAt(table, emitter);
  if (probability == sampling::Probability() || !HasArea(chosen.shape)) {
    return sampling::SpectralDensity(Density());
  }
  const Placement to_world = PlacementAt(table, chosen, lit.time);
  const math::Normalf<math::Light> normal =
      NormalAt(chosen.shape, math::Inverse(to_world)(point));
  const float scale = math::AreaScale(to_world, normal);
  const sampling::AreaDensity<math::Light> drawn =
      probability *
      sampling::AreaDensity<math::Light>(1.0F / AreaOf(chosen.shape));
  // SampleLight never draws on a light its transform flattens.
  if (!(scale > 0.0F) || !math::IsFinite(drawn.Value() / scale)) {
    return sampling::SpectralDensity(Density());
  }
  return sampling::SpectralDensity(
      sampling::ToSolidAngle(sampling::ToSpace(drawn, normal, to_world),
                             lit.point, point, EmittingSide(to_world, normal)));
}

}  // namespace umbra::light

UMBRA_ASSUME_NONNULL_END
