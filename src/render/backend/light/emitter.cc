// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device makes its table of emitters from the lights it holds.
// include/umbra/render/backend/light/emitter.h defines an emitter, its radiance
// and its power.
//
// A device makes the table in three steps:
//
// 1. AddEmitters reads the light's shape, and with it the emitter's kind. It
//    makes one emitter per instance. It rounds the instance's transforms from
//    double to float. It measures the area that the transforms give the shape
//    in the world. A point measures the sphere it stands for.
// 2. From the area, the light's terms and the instance's tilt factor,
//    AddEmitters computes the emitter's light and its power. An infinite
//    emitter's power depends on the size of the scene, which is not known yet.
//    So it is that of a scene of radius 1 m.
// 3. FinishEmitters multiplies the infinite emitters' powers by R², with R the
//    scene's radius. It turns the powers of all the emitters into running sums,
//    from which a random number picks an emitter
//    (include/umbra/render/backend/density/discrete_choice.h).

#include "umbra/render/backend/light/emitter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <variant>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/emission.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/light.h"
#include "umbra/render/backend/density/discrete_choice.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/light/shape_sampling.h"
#include "umbra/render/backend/spectrum/blackbody.h"

namespace umbra::render::backend::light {
namespace {

// Returns the area, in m², of `shape` placed by `to_world`. The area is the
// shape's own area times the mean factor by which the transform grows its
// pieces. A grid cuts the shape into cells of equal area, and WorldArea takes
// the factor at the middle of each cell. A rect and a disk need one cell, since
// they face one way. The area is 0 for a shape without an area.
double WorldArea(const LightShape& shape, const Placement& to_world) {
  if (!HasArea(shape)) {
    return 0.0;
  }
  const bool flat = shape.kind == LightShapeKind::kRect ||
                    shape.kind == LightShapeKind::kDisk;
  const std::size_t points = flat ? 1 : kAreaPoints;
  const auto midpoint = [points](std::size_t index) {
    return (static_cast<float>(index) + 0.5F) / static_cast<float>(points);
  };
  double sum = 0.0;
  for (std::size_t across = 0; across < points; ++across) {
    for (std::size_t around = 0; around < points; ++around) {
      const ShapeSample sample =
          SampleShape(shape, {midpoint(across), midpoint(around)});
      sum +=
          static_cast<double>(base::math::AreaScale(to_world, sample.normal));
    }
  }
  return sum / static_cast<double>(points * points) *
         static_cast<double>(AreaOf(shape));
}

// Returns I 2ᴱ m: the luminance by which the light's intensity, exposure and
// IES profile multiply its color. UsdLux scales the luminance by the
// profile's candelas as a plain number. So m is how many candelas the
// profile's mean holds.
base::quantity::Nits<double> LuminanceOf(const contract::prim::Light& light) {
  constexpr base::quantity::Candelas<double> kCandela(1.0);
  const double mean_of_profile =
      light.ies_profile.has_value() &&
              light.ies_profile->normalization !=
                  contract::prim::Normalization::kNormalized
          ? base::quantity::Candelas<double>(light.ies_profile->power) /
                kCandela
          : 1.0;
  return base::quantity::Nits<double>(light.intensity) *
         base::quantity::ToLinearScale(
             base::quantity::Stops<double>(light.exposure)) *
         mean_of_profile;
}

// Returns `color` times `scale`, as an emitter holds it. Each channel lies
// within [0, kBrightest]. A channel that is NaN or negative becomes 0.
base::colorimetry::Color Scaled(const base::colorimetry::Color& color,
                                double scale) {
  const auto scaled = [scale](float channel) {
    const double light = static_cast<double>(channel) * scale;
    return light > 0.0 ? static_cast<float>(
                             std::min(light, static_cast<double>(kBrightest)))
                       : 0.0F;
  };
  const auto& [red, green, blue] = color.rgb;
  return {.rgb = {scaled(red), scaled(green), scaled(blue)}};
}

// Returns the cosine of the half-angle `angle` of a light's cone. Returns
// kNoCone for an angle of π (180°) or more, which leaves no direction out.
float ConeCosineOf(base::quantity::Radians<float> angle) {
  return angle < base::quantity::Radians<float>(std::numbers::pi_v<float>)
             ? base::math::Cos(angle)
             : kNoCone;
}

// Returns f, the part of the light of `emitter` that its cone lets through.
double ThroughCone(const Emitter& emitter) {
  const auto cosine = static_cast<double>(std::max(emitter.cone_cosine, -1.0F));
  if (emitter.kind == EmitterKind::kPoint ||
      emitter.shape.kind == LightShapeKind::kSphere ||
      emitter.shape.kind == LightShapeKind::kCylinder) {
    return 0.5 * (1.0 - cosine);
  }
  return cosine > 0.0 ? 1.0 - (cosine * cosine) : 1.0;
}

// Places `emitter` where `instance` is, and appends its transforms to those of
// `arrays`. Widens the emitter's reach to hold each placement. Returns the
// area in the world of `measured`, in m², as the mean over its motion samples.
double Place(const contract::prim::LightInstance& instance,
             const LightShape& measured, Emitter& emitter,
             EmitterArrays& arrays) {
  emitter.first_placement =
      PlacementIndex(static_cast<std::uint32_t>(arrays.placements.size()));
  emitter.placements =
      PlacementCount(static_cast<std::uint32_t>(instance.to_world.size()));
  double area = 0.0;
  for (const auto& transform : instance.to_world) {
    const Placement to_world(transform);
    arrays.placements.push_back(to_world);
    area += WorldArea(measured, to_world);
    emitter.reach = Larger(
        emitter.reach, base::math::ReachOf(BoundsOf(emitter.shape), to_world));
  }
  return area / static_cast<double>(instance.to_world.size());
}

// The luminance Y of the light of `emitter`, before its tint, in its unit.
double YOf(const Emitter& emitter) {
  return std::max(0.0, static_cast<double>(std::get<1>(
                           base::colorimetry::ToXyz(emitter.light).xyz)));
}

// Returns sin² θ for the half-angle θ of a distant light whose `spread` is
// 1 − cos θ, since (1 − cos θ)(1 + cos θ) = sin² θ.
double SquaredSineOf(double spread) { return spread * (2.0 - spread); }

// Returns the share of a hemisphere's light that a distant light of `spread`
// gives a surface facing it: sin² θ up to 90°, and 1 beyond, where the surface
// sees a whole hemisphere of the light.
double FacingShareOf(double spread) {
  return spread < 1.0 ? spread * (2.0 - spread) : 1.0;
}

// Returns the power of `emitter`, whose area in the world is `area` m². An
// infinite emitter's is for a scene of radius 1 m. Returns 0 when the result
// is not finite, as for a light whose size overflows.
double PowerOf(const Emitter& emitter, double area) {
  const double luminance = YOf(emitter);
  double power = 0.0;
  switch (emitter.kind) {
    case EmitterKind::kShape:
      power = std::numbers::pi * luminance * area * ThroughCone(emitter);
      break;
    case EmitterKind::kPoint:
      power = 4.0 * std::numbers::pi * luminance * ThroughCone(emitter);
      break;
    case EmitterKind::kDistant: {
      const auto spread = static_cast<double>(emitter.spread);
      const double illuminance =
          spread > 0.0 ? std::numbers::pi * luminance * FacingShareOf(spread)
                       : luminance;
      power = std::numbers::pi * illuminance;
      break;
    }
    case EmitterKind::kDome:
      power = 4.0 * std::numbers::pi * std::numbers::pi * luminance;
      break;
  }
  return std::isfinite(power) ? power : 0.0;
}

// 1 − cos θ, for the half-angle θ of a distant light of `angular_diameter`.
// θ is within [0, π]. 2 sin²(θ/2) keeps the digits that 1 − cos θ loses for a
// small θ.
double SpreadOf(base::quantity::Radians<double> angular_diameter) {
  const double half =
      std::clamp(angular_diameter.Value() / 2.0, 0.0, std::numbers::pi);
  const double sine = std::sin(half / 2.0);
  return 2.0 * sine * sine;
}

// What every instance of a light shares, before it is placed.
struct Common {
  // The emitter, without its placements, light or reach.
  Emitter emitter;
  // The shape whose area the emitter measures: its own for a shape, the
  // sphere of its radius for a point. None for an infinite emitter.
  std::optional<LightShape> measured;
};

// Returns the kind of `light`, with its shape and what it measures. Returns
// none for a portal.
std::optional<Common> KindOf(const contract::prim::Light& light) {
  Common common;
  if (const std::optional<LightShape> shape = ShapeOf(light.shape)) {
    common.emitter.shape = *shape;
    common.measured = *shape;
  } else if (const auto* const sphere =
                 std::get_if<contract::prim::Light::Sphere>(&light.shape)) {
    common.emitter.kind = EmitterKind::kPoint;
    common.measured = LightShape{
        .kind = LightShapeKind::kSphere,
        .radius = base::quantity::Meters<float>(sphere->radius),
        .width = {},
        .height = {},
        .length = {},
    };
  } else if (const auto* const distant =
                 std::get_if<contract::prim::Light::Distant>(&light.shape)) {
    common.emitter.kind = EmitterKind::kDistant;
    common.emitter.spread =
        static_cast<float>(SpreadOf(distant->angular_diameter));
  } else if (std::holds_alternative<contract::prim::Light::Dome>(light.shape)) {
    common.emitter.kind = EmitterKind::kDome;
  } else {
    return std::nullopt;
  }
  return common;
}

// Returns s, the solid angle that a normalized distant light of `spread`
// divides its luminance by: π sin² θ up to 90°, and (2 − sin² θ) π beyond. It
// is 1 for a spread of 0.
double DistantSizeOf(double spread) {
  if (spread == 0.0) {
    return 1.0;
  }
  const double squared_sine = SquaredSineOf(spread);
  return spread <= 1.0 ? std::numbers::pi * squared_sine
                       : (2.0 - squared_sine) * std::numbers::pi;
}

// Returns s, the size that `light` divides its luminance by when it
// normalizes its power. `emitter` is one of its emitters, of `area` m² in the
// world. Returns 0 for a size of 0, which leaves no light.
double SizeOf(const contract::prim::Light& light, const Emitter& emitter,
              double area) {
  if (light.normalization != contract::prim::Normalization::kNormalized) {
    return 1.0;
  }
  switch (emitter.kind) {
    case EmitterKind::kShape:
      return area;
    case EmitterKind::kPoint:
      // J = L / (4π r²) · π r².
      return 4.0;
    case EmitterKind::kDistant:
      return DistantSizeOf(static_cast<double>(emitter.spread));
    case EmitterKind::kDome:
      return 1.0;
  }
  return 1.0;
}

// Returns the factor by which an emitter of `light`, of `area` m², multiplies
// the light's luminance before its size: the area of a point's sphere over 4,
// and 1 for the other kinds. A normalized point divides it out again.
double ExtentOf(const contract::prim::Light& light, const Emitter& emitter,
                double area) {
  return emitter.kind == EmitterKind::kPoint &&
                 light.normalization !=
                     contract::prim::Normalization::kNormalized
             ? area / 4.0
             : 1.0;
}

}  // namespace

SceneSphere SphereAround(const base::math::Boxf<base::math::World>& box) {
  const base::math::Vectorf<base::math::World> diagonal = box.Max() - box.Min();
  // The empty box has its min corner above its max.
  if (diagonal.x() < 0.0F || diagonal.y() < 0.0F || diagonal.z() < 0.0F) {
    return {};
  }
  const base::math::Normalization<base::math::World, float> half =
      base::math::Normalized(0.5F * diagonal);
  return {
      .center = box.Min() + (0.5F * diagonal),
      .radius = base::quantity::Meters<float>(half.length),
  };
}

void AddEmitters(const contract::prim::Light& light, EmitterArrays& arrays) {
  std::optional<Common> common = KindOf(light);
  if (!common.has_value()) {
    return;
  }
  common->emitter.light = light.color;
  common->emitter.blackbody =
      light.color_temperature.has_value()
          ? spectrum::BlackbodyOf(*light.color_temperature)
          : spectrum::Blackbody();
  if (common->emitter.kind == EmitterKind::kShape ||
      common->emitter.kind == EmitterKind::kPoint) {
    common->emitter.cone_cosine = ConeCosineOf(light.cone_angle);
  }
  // The luminance as a number of nits. The terms below turn it into the
  // unit of the emitter's kind: nits, candelas or lux (Emitter::light).
  const double luminance =
      LuminanceOf(light) / base::quantity::Nits<double>(1.0);
  auto tilt = light.tilt_factors.begin();
  for (const contract::prim::LightInstance& instance : light.instances) {
    Emitter emitter = common->emitter;
    const double area = Place(instance, common->measured.value_or(LightShape()),
                              emitter, arrays);
    double scale = luminance * ExtentOf(light, emitter, area);
    if (tilt != light.tilt_factors.end()) {
      scale *= static_cast<double>(*tilt);
      ++tilt;
    }
    // A light of no size emits nothing, rather than a division by 0.
    const double size = SizeOf(light, emitter, area);
    scale = size > 0.0 ? scale / size : 0.0;
    emitter.light = Scaled(light.color, scale);
    if (emitter.kind == EmitterKind::kDome ||
        (emitter.kind == EmitterKind::kDistant && emitter.spread > 0.0F)) {
      arrays.infinite.emplace_back(
          static_cast<std::uint32_t>(arrays.emitters.size()));
    }
    arrays.emitters.push_back(emitter);
    arrays.powers.push_back(PowerOf(emitter, area));
  }
}

void AppendEmitters(const EmitterArrays& from, EmitterArrays& into) {
  // Each emitter of `from` moves behind the emitters of `into`, and its
  // placements behind those of `into`.
  const EmitterCount emitters(static_cast<std::uint32_t>(into.emitters.size()));
  const PlacementCount placements(
      static_cast<std::uint32_t>(into.placements.size()));
  for (Emitter emitter : from.emitters) {
    emitter.first_placement += placements;
    into.emitters.push_back(emitter);
  }
  into.placements.insert(into.placements.end(), from.placements.begin(),
                         from.placements.end());
  into.powers.insert(into.powers.end(), from.powers.begin(), from.powers.end());
  for (const EmitterIndex index : from.infinite) {
    into.infinite.push_back(index + emitters);
  }
}

void FinishEmitters(EmitterArrays& arrays, const SceneSphere& scene) {
  arrays.scene = scene;
  const auto radius = static_cast<double>(scene.radius.Value());
  for (std::size_t index = 0; index < arrays.emitters.size(); ++index) {
    const EmitterKind kind = arrays.emitters.at(index).kind;
    if (kind == EmitterKind::kDistant || kind == EmitterKind::kDome) {
      double& power = arrays.powers.at(index);
      power = std::isfinite(power * radius * radius) ? power * radius * radius
                                                     : 0.0;
    }
  }
  arrays.cumulative = density::CumulativeOf(arrays.powers);
}

}  // namespace umbra::render::backend::light
