// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One light sample: a point drawn on one of the lights, or a direction drawn
// toward one, for a point of a surface that the lights shine on. The code is
// single-source and on the hot path, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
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
// The other kinds of emitter draw in their own way, after the same choice:
//
// - A distant light of angle above 0, or a dome, draws a direction
//   (include/umbra/light/infinite_lights.h). Its density is per steradian
//   already, times Pᵢ.
// - A point, or a distant light of angle 0, is a delta: it has one direction,
//   and no density (include/umbra/sampling/sampled_density.h). The sample
//   then holds the light that arrives, divided by Pᵢ. A point's intensity J
//   gives the illuminance J / d² at distance d, on a surface that faces it.
//   A distant light's illuminance arrives whole.
//
// For example, a point of 10 cd is chosen half of the time, 2 m away. The
// sample holds 10 / 4 / (1/2) = 5 lux.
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
#include <optional>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/light/emitter.h"
#include "umbra/light/infinite_lights.h"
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
  // The two that place the point on it, or draw the direction toward it.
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
  // The point, in the world. For an infinite emitter, it is a point beyond
  // the scene, where a shadow ray ends (BeyondScene).
  math::Pointf<math::World> point;
  // The normal there, of the side the light emits from. For a point or an
  // infinite emitter, it faces the shaded point.
  math::Normalf<math::World> normal;
  // From the shaded point to it.
  math::Directionf<math::World> direction;
  // The radiance the light sends from it to the shaded point, if nothing
  // stands between them. For a delta, it is the illuminance that arrives on a
  // surface facing the light, divided by the probability of the choice. It is
  // finite, and 0 where the light sends nothing.
  spectrum::SampledSpectrum radiance;
  // The density of `direction`, with the choice of the emitter included. It is
  // the same at every wavelength. It is infinite where the light has no finite
  // density (see the file's description). It is a delta for a delta.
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

// The emitter that a sample chose, where it is at the path's time.
struct Chosen {
  // The probability it was chosen with.
  sampling::Probability probability;
  // The emitter.
  Emitter emitter;
  // Where it is.
  Placement to_world;
};

// The point and the direction a sample draws, before the light it carries.
struct Drawn {
  // See LightSample.
  math::Pointf<math::World> point;
  // See LightSample.
  math::Normalf<math::World> normal;
  // See LightSample.
  math::Directionf<math::World> direction;
  // See LightSample.
  sampling::SampledDensity<sampling::SolidAngleDensity<math::World>> density;
};

// Returns a point drawn at `uniform` on `chosen`, a shape, for the point
// `lit`. Returns none where the shape has no finite density.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Drawn> DrawOnShape(
    const Chosen& chosen, const LitPoint& lit,
    const math::Point2f<math::UnitSquare>& uniform) UMBRA_NONBLOCKING {
  const ShapeSample on_shape = SampleShape(chosen.emitter.shape, uniform);
  const sampling::AreaDensity<math::Light> drawn =
      chosen.probability * on_shape.density;
  const float scale = math::AreaScale(chosen.to_world, on_shape.normal);
  // The transform flattens the light, or shrinks it until its density
  // overflows.
  if (!(scale > 0.0F) || !math::IsFinite(drawn.Value() / scale)) {
    return std::nullopt;
  }
  const math::Pointf<math::World> point = chosen.to_world(on_shape.point);
  const math::Normalf<math::World> normal =
      EmittingSide(chosen.to_world, on_shape.normal);
  const sampling::SolidAngleDensity<math::World> density =
      sampling::ToSolidAngle(
          sampling::ToSpace(drawn, on_shape.normal, chosen.to_world), lit.point,
          point, normal);
  // The light is seen edge on, or it lies so near the shaded point that the
  // square of the distance rounds to 0.
  if (!math::IsFinite(density.Value()) ||
      density == sampling::SolidAngleDensity<math::World>()) {
    return std::nullopt;
  }
  const math::Directionf<math::World> direction =
      math::Normalized(point - lit.point).direction;
  UMBRA_ENSURES(math::IsUnitLength(direction),
                "the density of a point at no distance is infinite");
  return Drawn{
      .point = point,
      .normal = normal,
      .direction = direction,
      .density = sampling::SpectralDensity(density),
  };
}

// Returns the direction toward `chosen`, a point or a distant light of angle
// 0, from `lit`. Returns none for a point at no distance. `scene` places the
// end of a distant light's shadow ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Drawn> DrawDelta(
    const Chosen& chosen, const LitPoint& lit,
    const SceneSphere& scene) UMBRA_NONBLOCKING {
  if (chosen.emitter.kind == EmitterKind::kDistant) {
    const math::Directionf<math::World> direction =
        TowardDistant(chosen.to_world);
    return Drawn{
        .point = BeyondScene(scene, lit.point, direction),
        .normal = math::Normalf<math::World>::Along(-direction.AsVector()),
        .direction = direction,
        .density = sampling::Delta{},
    };
  }
  const math::Pointf<math::World> point =
      chosen.to_world(math::Pointf<math::Light>());
  const math::Normalization<math::World, float> toward =
      math::Normalized(point - lit.point);
  if (!(toward.length * toward.length > 0.0F)) {
    return std::nullopt;
  }
  return Drawn{
      .point = point,
      .normal = math::Normalf<math::World>::Along(-toward.direction.AsVector()),
      .direction = toward.direction,
      .density = sampling::Delta{},
  };
}

// Returns a direction drawn at `uniform` toward `chosen`, a dome or a distant
// light of angle above 0, from `lit`. `scene` places the end of its shadow
// ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline Drawn DrawInfinite(
    const Chosen& chosen, const LitPoint& lit, const SceneSphere& scene,
    const math::Point2f<math::UnitSquare>& uniform) UMBRA_NONBLOCKING {
  const InfiniteSample sample =
      SampleInfinite(chosen.emitter, chosen.to_world, uniform);
  return {
      .point = BeyondScene(scene, lit.point, sample.direction),
      .normal = math::Normalf<math::World>::Along(-sample.direction.AsVector()),
      .direction = sample.direction,
      .density = sampling::SpectralDensity(chosen.probability * sample.density),
  };
}

// Returns the light that `chosen` sends along `drawn`, from `lit`, at
// `wavelengths`. A delta's light is divided by the probability of its choice.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum LightAlong(
    const Chosen& chosen, const Drawn& drawn, const LitPoint& lit,
    const spectrum::PathWavelengths& wavelengths,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  const Emitter& emitter = chosen.emitter;
  switch (emitter.kind) {
    case EmitterKind::kShape:
      return RadianceOf(emitter, chosen.to_world,
                        {
                            .normal = drawn.normal,
                            .toward = -drawn.direction,
                        },
                        wavelengths, tables);
    case EmitterKind::kPoint: {
      const math::Normalization<math::World, float> toward =
          math::Normalized(drawn.point - lit.point);
      const float per_choice =
          1.0F / (toward.length * toward.length * chosen.probability.Value());
      return math::IsFinite(per_choice)
                 ? per_choice * RadianceOf(emitter, chosen.to_world,
                                           {
                                               .normal = drawn.normal,
                                               .toward = -drawn.direction,
                                           },
                                           wavelengths, tables)
                 : spectrum::SampledSpectrum();
    }
    case EmitterKind::kDistant:
    case EmitterKind::kDome:
      break;
  }
  const spectrum::SampledSpectrum light =
      SpectrumOf(emitter, wavelengths, tables);
  return IsDelta(emitter) ? (1.0F / chosen.probability.Value()) * light : light;
}

// Returns the point or the direction that a sample draws at `uniform` from
// `lit`, toward `chosen` of `table`. Returns none where it has no finite
// density.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Drawn> Draw(
    const EmitterTable& table, const Chosen& chosen, const LitPoint& lit,
    const math::Point2f<math::UnitSquare>& uniform) UMBRA_NONBLOCKING {
  if (chosen.emitter.kind == EmitterKind::kShape) {
    return DrawOnShape(chosen, lit, uniform);
  }
  if (IsDelta(chosen.emitter)) {
    return DrawDelta(chosen, lit, table.scene);
  }
  return DrawInfinite(chosen, lit, table.scene, uniform);
}

}  // namespace light_sampling_internal

// Returns a point drawn at `uniforms` on one of the emitters of `table`, or a
// direction toward one, for the point `lit`. The sample holds the light that
// the emitter sends there at `wavelengths`. At least one emitter of `table`
// has power, so the table's running sums are not empty.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightSample SampleLight(
    const EmitterTable& table, const LitPoint& lit,
    const spectrum::PathWavelengths& wavelengths, const LightUniforms& uniforms,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  namespace internal = light_sampling_internal;
  UMBRA_EXPECTS(math::IsFinite(lit.point), "a ray meets a surface at a point");
  const sampling::Choice choice =
      sampling::Choose(table.cumulative, uniforms.choice);
  const Emitter& emitter = EmitterAt(table, choice.index);
  const internal::Chosen chosen{
      .probability = choice.probability,
      .emitter = emitter,
      .to_world = PlacementAt(table, emitter, lit.time),
  };
  const std::optional<internal::Drawn> drawn =
      internal::Draw(table, chosen, lit, uniforms.point);
  if (!drawn.has_value()) {
    return internal::Nothing(choice.index);
  }
  return {
      .emitter = choice.index,
      .point = drawn->point,
      .normal = drawn->normal,
      .direction = drawn->direction,
      .radiance =
          internal::LightAlong(chosen, *drawn, lit, wavelengths, tables),
      .density = drawn->density,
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

// Returns the density per steradian with which SampleLight draws `direction`
// toward the infinite emitter `emitter` of `table`, at `time`. The density
// includes the choice of the emitter. A ray that leaves the scene along
// `direction` sees the emitter. Multiple importance sampling weighs that ray
// against this density. The density is 0 for an emitter that is never chosen,
// and outside a distant light's cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampling::SpectralDensity<
    sampling::SolidAngleDensity<math::World>>
DensityToward(const EmitterTable& table, std::uint32_t emitter, float time,
              const math::Directionf<math::World>& direction)
    UMBRA_NONBLOCKING {
  const Emitter& chosen = EmitterAt(table, emitter);
  UMBRA_EXPECTS(chosen.kind == EmitterKind::kDome ||
                    (chosen.kind == EmitterKind::kDistant && !IsDelta(chosen)),
                "a ray that leaves the scene sees only infinite emitters");
  return sampling::SpectralDensity(
      sampling::ProbabilityOf(table.cumulative, emitter) *
      InfiniteDensity(chosen, PlacementAt(table, chosen, time), direction));
}

// A ray that leaves the scene.
struct Escape {
  // Where it goes.
  math::Directionf<math::World> direction;
  // Its time, from 0 when the shutter opens to 1 when it closes.
  float time = 0.0F;
};

// Returns the radiance that the infinite emitter `emitter` of `table` sends
// back along `escape`, at `wavelengths`. This is how a ray sees a dome, or a
// distant light within its cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum
InfiniteEmissionOf(const EmitterTable& table, std::uint32_t emitter,
                   const Escape& escape,
                   const spectrum::PathWavelengths& wavelengths,
                   const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  const Emitter& seen = EmitterAt(table, emitter);
  return InfiniteRadiance(seen, PlacementAt(table, seen, escape.time),
                          escape.direction, wavelengths, tables);
}

}  // namespace umbra::light

UMBRA_ASSUME_NONNULL_END
