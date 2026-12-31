// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One light sample: a point drawn at random on one of the lights, for a point
// of a surface that the lights shine on. This file owns light sampling.
//
// The problem. A surface shows the light that reaches it from every direction
// (include/umbra/render/backend/integrator/direct_light.h). There are too many
// directions to try them all, so a renderer tries a few at random, and
// averages. But a lamp is a small part of what a surface sees. If the lamp
// fills one direction in 10 000, then 9 999 tries of 10 000 find nothing, and
// one finds a great deal. The image is black, with bright specks.
//
// The solution. Choose a point on a light first, and take the direction to that
// point:
//
//        directions at random            a point on the light
//
//               ━━━ light                       ━●━ light
//      ╲    │     ╱                             ╱
//        ╲  │   ╱                             ╱
//          ╲│ ╱                             ╱
//    ───────●─────────                ─────●───────────
//     most miss the light              each aims at the light
//
// Every sample now aims at a light. What is left is to see whether anything
// stands in between, which a shadow ray does.
//
// One sample draws one light:
//
// 1. It chooses the emitter i, with the probability Pᵢ. A more powerful emitter
//    is chosen more often (include/umbra/render/backend/light/emitter.h).
// 2. It draws a point on that emitter, evenly over its area Aᵢ
//    (include/umbra/render/backend/light/shape_sampling.h).
//
// The density. Aiming at the lights makes some directions far more likely than
// others. To make up for that, the renderer divides the light of each sample by
// the density of its direction: how thickly the samples fall there, per
// steradian (include/umbra/render/backend/density/density.h). The code finds it
// step by step:
//
//   1/Aᵢ           per square meter, in the light's own space
//   × Pᵢ           the emitter is chosen only that often
//   ÷ scale        per square meter in the world. The scale is how many times
//                  the light's transform grows a small piece there
//   × d² / cos θ   per steradian, seen from the surface at distance d. θ is the
//                  angle between the light's normal and the line to the surface
//
// The last step is there because a piece of a light fills fewer directions when
// it is farther away, or turned aside. For example, a rect of 2 m², not scaled,
// is chosen half of the time. It faces a point 3 m away. The density is
// ½ · ½ · 3² / 1 = 2.25 per steradian.
//
// The density returned includes the choice. So the renderer divides by it, and
// by nothing else (docs/adr/0068-densities-are-typed-by-their-measure.md). Each
// sample sees one light, and the average of many samples holds them all.
//
// The other kinds of emitter. Each is chosen in the same way, and then drawn in
// its own:
//
// - Toward a dome, or a distant light of angle above 0, the sample draws a
//   direction (include/umbra/render/backend/light/infinite_lights.h). Its
//   density is per steradian already, and is multiplied by Pᵢ.
// - A point, or a distant light of angle 0, is a delta: it lies in one
//   direction, and has no density
//   (include/umbra/render/backend/density/sampled_density.h). The sample holds
//   the light that arrives, in lux, divided by Pᵢ. From a point of intensity J,
//   J / d² arrives at distance d, on a surface that faces it: twice as far
//   away, its light spreads over four times the area. A distant light's lux
//   arrive whole.
//
// For example, a point of 10 cd is chosen half of the time, 2 m away. The
// sample holds 10 / 2² / ½ = 5 lux.
//
// Samples that give nothing. The point drawn may face away from the surface, or
// the surface may lie outside the light's cone. The radiance is then 0, and
// needs no shadow ray. In three cases the density is not finite either:
//
// - the light is seen edge on;
// - the light's transform flattens it to nothing;
// - the light touches the surface at the shaded point.
//
// SampleLight then returns a radiance of 0 and an infinite density. The
// quotient is 0, and never a NaN.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Peter Shirley, Changyaw Wang and Kurt Zimmerman, "Monte Carlo Techniques
//   for Direct Lighting Calculations", ACM Transactions on Graphics 15(1),
//   1996, doi:10.1145/226150.226151. Sampling lights by area, and one light
//   among many by its share of the light.

#pragma once

#include <limits>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/discrete_choice.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/infinite_lights.h"
#include "umbra/render/backend/light/shape_sampling.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::light {

// The uniform numbers a sample of the lights takes
// (include/umbra/base/quantity/uniform_number.h).
struct LightUniforms {
  // The one that chooses the emitter.
  base::quantity::UniformNumber choice;
  // The two that place the point on it, or draw the direction toward it.
  base::math::Point2f<base::math::UnitSquare> point;
};

// Where and when a light is sampled from.
struct LitPoint {
  // The shaded point, in the world.
  base::math::Pointf<base::math::World> point;
  // The time of the path, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
};

// A point drawn on one of the lights, as the shaded point sees it.
struct LightSample {
  // The emitter it lies on, by its index in the table.
  EmitterIndex emitter;
  // The point, in the world. For an infinite emitter, it is a point beyond
  // the scene, where a shadow ray ends (BeyondScene).
  base::math::Pointf<base::math::World> point;
  // The normal there, of the side the light emits from. For a point or an
  // infinite emitter, it faces the shaded point.
  base::math::Normalf<base::math::World> normal;
  // From the shaded point to it.
  base::math::Directionf<base::math::World> direction;
  // The radiance the light sends from it to the shaded point, if nothing
  // stands between them. For a delta, it is the illuminance that arrives on a
  // surface facing the light, divided by the probability of the choice. It is
  // finite, and 0 where the light sends nothing.
  spectrum::SampledSpectrum radiance;
  // The density of `direction`, with the choice of the emitter included. It is
  // the same at every wavelength. It is infinite where the light has no finite
  // density (see the file's description). It is a delta for a delta.
  density::SampledDensity<density::SolidAngleDensity<base::math::World>>
      density;
};

namespace light_sampling_internal {

// Returns the sample of an emitter that has no finite density. The sample has
// no radiance and an infinite density. No caller reads its point, its normal or
// its direction.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightSample Nothing(EmitterIndex emitter)
    UMBRA_NONBLOCKING {
  const base::math::Vectorf<base::math::World> upward(0.0F, 0.0F, 1.0F);
  return {
      .emitter = emitter,
      .point = {},
      .normal = base::math::Normalf<base::math::World>::Along(upward),
      .direction = base::math::Directionf<base::math::World>::FromUnit(upward),
      .radiance = {},
      .density = density::SpectralDensity(
          density::SolidAngleDensity<base::math::World>(
              std::numeric_limits<float>::infinity())),
  };
}

// The emitter that a sample chose, where it is at the path's time.
struct Chosen {
  // The probability it was chosen with.
  density::Probability probability;
  // The emitter.
  Emitter emitter;
  // Where it is.
  Placement to_world;
};

// The point and the direction a sample draws, before the light it carries.
struct Drawn {
  // See LightSample.
  base::math::Pointf<base::math::World> point;
  // See LightSample.
  base::math::Normalf<base::math::World> normal;
  // See LightSample.
  base::math::Directionf<base::math::World> direction;
  // See LightSample.
  density::SampledDensity<density::SolidAngleDensity<base::math::World>>
      density;
};

// Returns a point drawn at `uniform` on `chosen`, a shape, for the point
// `lit`. Returns none where the shape has no finite density.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Drawn> DrawOnShape(
    const Chosen& chosen, const LitPoint& lit,
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  const ShapeSample on_shape = SampleShape(chosen.emitter.shape, uniform);
  const density::AreaDensity<base::math::Light> drawn =
      chosen.probability * on_shape.density;
  const float scale = base::math::AreaScale(chosen.to_world, on_shape.normal);
  // The transform flattens the light, or shrinks it until its density
  // overflows.
  if (!(scale > 0.0F) || !base::math::IsFinite(drawn.Value() / scale)) {
    return std::nullopt;
  }
  const base::math::Pointf<base::math::World> point =
      chosen.to_world(on_shape.point);
  const base::math::Normalf<base::math::World> normal =
      EmittingSide(chosen.to_world, on_shape.normal);
  const density::SolidAngleDensity<base::math::World> density =
      density::ToSolidAngle(
          density::ToSpace(drawn, on_shape.normal, chosen.to_world), lit.point,
          point, normal);
  // The light is seen edge on, or it lies so near the shaded point that the
  // square of the distance rounds to 0.
  if (!base::math::IsFinite(density.Value()) ||
      density == density::SolidAngleDensity<base::math::World>()) {
    return std::nullopt;
  }
  const base::math::Directionf<base::math::World> direction =
      base::math::Normalized(point - lit.point).direction;
  UMBRA_ENSURES(base::math::IsUnitLength(direction),
                "the density of a point at no distance is infinite");
  return Drawn{
      .point = point,
      .normal = normal,
      .direction = direction,
      .density = density::SpectralDensity(density),
  };
}

// Returns the direction toward `chosen`, a point or a distant light of angle
// 0, from `lit`. Returns none for a point at no distance. `scene` places the
// end of a distant light's shadow ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Drawn> DrawDelta(
    const Chosen& chosen, const LitPoint& lit,
    const SceneSphere& scene) UMBRA_NONBLOCKING {
  if (chosen.emitter.kind == EmitterKind::kDistant) {
    const base::math::Directionf<base::math::World> direction =
        TowardDistant(chosen.to_world);
    return Drawn{
        .point = BeyondScene(scene, lit.point, direction),
        .normal = base::math::Normalf<base::math::World>::Along(
            -direction.AsVector()),
        .direction = direction,
        .density = density::Delta{},
    };
  }
  const base::math::Pointf<base::math::World> point =
      chosen.to_world(base::math::Pointf<base::math::Light>());
  const base::math::Normalization<base::math::World, float> toward =
      base::math::Normalized(point - lit.point);
  if (!(toward.length * toward.length > 0.0F)) {
    return std::nullopt;
  }
  return Drawn{
      .point = point,
      .normal = base::math::Normalf<base::math::World>::Along(
          -toward.direction.AsVector()),
      .direction = toward.direction,
      .density = density::Delta{},
  };
}

// Returns a direction drawn at `uniform` toward `chosen`, a dome or a distant
// light of angle above 0, from `lit`. `scene` places the end of its shadow
// ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline Drawn DrawInfinite(
    const Chosen& chosen, const LitPoint& lit, const SceneSphere& scene,
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  const InfiniteSample sample =
      SampleInfinite(chosen.emitter, chosen.to_world, uniform);
  return {
      .point = BeyondScene(scene, lit.point, sample.direction),
      .normal = base::math::Normalf<base::math::World>::Along(
          -sample.direction.AsVector()),
      .direction = sample.direction,
      .density = density::SpectralDensity(chosen.probability * sample.density),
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
      const base::math::Normalization<base::math::World, float> toward =
          base::math::Normalized(drawn.point - lit.point);
      const float per_choice =
          1.0F / (toward.length * toward.length * chosen.probability.Value());
      return base::math::IsFinite(per_choice)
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
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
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
  UMBRA_EXPECTS(base::math::IsFinite(lit.point),
                "a ray meets a surface at a point");
  const density::Choice<EmitterTag> choice =
      density::Choose<EmitterTag>(table.cumulative, uniforms.choice);
  const Emitter& emitter = EmitterAt(table, choice.index);
  const internal::Chosen chosen{
      .probability = choice.probability,
      .emitter = emitter,
      .to_world = PlacementAt(table, emitter, lit.time),
  };
  const std::optional<internal::Drawn> drawn =
      light_sampling_internal::Draw(table, chosen, lit, uniforms.point);
  if (!drawn.has_value()) {
    return light_sampling_internal::Nothing(choice.index);
  }
  return {
      .emitter = choice.index,
      .point = drawn->point,
      .normal = drawn->normal,
      .direction = drawn->direction,
      .radiance = light_sampling_internal::LightAlong(chosen, *drawn, lit,
                                                      wavelengths, tables),
      .density = drawn->density,
  };
}

// Returns the density per steradian with which SampleLight draws `point` of
// the emitter `emitter` of `table`, for `lit`. The density includes the choice
// of the emitter. A ray from `lit` met the emitter at `point`. Multiple
// importance sampling weighs that ray against this density
// (include/umbra/render/backend/density/mis_weight.h). The density is 0 for an
// emitter that is never chosen, or that its transform flattens. It is infinite
// where the light is seen edge on.
UMBRA_HOST_DEVICE [[nodiscard]] inline density::SpectralDensity<
    density::SolidAngleDensity<base::math::World>>
DensityOf(const EmitterTable& table, const LitPoint& lit, EmitterIndex emitter,
          const base::math::Pointf<base::math::World>& point)
    UMBRA_NONBLOCKING {
  using Density = density::SolidAngleDensity<base::math::World>;
  UMBRA_EXPECTS(base::math::IsFinite(lit.point) && base::math::IsFinite(point),
                "a ray meets a surface, and a light, at a point");
  const density::Probability probability =
      density::ProbabilityOf(table.cumulative, emitter);
  const Emitter& chosen = EmitterAt(table, emitter);
  if (probability == density::Probability() || !HasArea(chosen.shape)) {
    return density::SpectralDensity(Density());
  }
  const Placement to_world = PlacementAt(table, chosen, lit.time);
  const base::math::Normalf<base::math::Light> normal =
      NormalAt(chosen.shape, base::math::Inverse(to_world)(point));
  const float scale = base::math::AreaScale(to_world, normal);
  const density::AreaDensity<base::math::Light> drawn =
      probability *
      density::AreaDensity<base::math::Light>(1.0F / AreaOf(chosen.shape));
  // SampleLight never draws on a light its transform flattens.
  if (!(scale > 0.0F) || !base::math::IsFinite(drawn.Value() / scale)) {
    return density::SpectralDensity(Density());
  }
  return density::SpectralDensity(
      density::ToSolidAngle(density::ToSpace(drawn, normal, to_world),
                            lit.point, point, EmittingSide(to_world, normal)));
}

// Returns the density per steradian with which SampleLight draws `direction`
// toward the infinite emitter `emitter` of `table`, at `time`. The density
// includes the choice of the emitter. A ray that leaves the scene along
// `direction` sees the emitter. Multiple importance sampling weighs that ray
// against this density. The density is 0 for an emitter that is never chosen,
// and outside a distant light's cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline density::SpectralDensity<
    density::SolidAngleDensity<base::math::World>>
DensityToward(const EmitterTable& table, EmitterIndex emitter,
              base::quantity::ShutterFraction time,
              const base::math::Directionf<base::math::World>& direction)
    UMBRA_NONBLOCKING {
  const Emitter& chosen = EmitterAt(table, emitter);
  UMBRA_EXPECTS(chosen.kind == EmitterKind::kDome ||
                    (chosen.kind == EmitterKind::kDistant && !IsDelta(chosen)),
                "a ray that leaves the scene sees only infinite emitters");
  return density::SpectralDensity(
      density::ProbabilityOf(table.cumulative, emitter) *
      InfiniteDensity(chosen, PlacementAt(table, chosen, time), direction));
}

// A ray that leaves the scene.
struct Escape {
  // Where it goes.
  base::math::Directionf<base::math::World> direction;
  // Its time, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
};

// Returns the radiance that the infinite emitter `emitter` of `table` sends
// back along `escape`, at `wavelengths`. This is how a ray sees a dome, or a
// distant light within its cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum
InfiniteEmissionOf(const EmitterTable& table, EmitterIndex emitter,
                   const Escape& escape,
                   const spectrum::PathWavelengths& wavelengths,
                   const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  const Emitter& seen = EmitterAt(table, emitter);
  return InfiniteRadiance(seen, PlacementAt(table, seen, escape.time),
                          escape.direction, wavelengths, tables);
}

}  // namespace umbra::render::backend::light

UMBRA_ASSUME_NONNULL_END
