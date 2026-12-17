// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device makes its table of emitters from the lights it holds.
// include/umbra/light/emitter.h defines an emitter, its radiance and its power.
//
// A device makes the table in three steps:
//
// 1. AddEmitters reads the light's shape, and makes one emitter per instance.
//    It narrows the instance's transforms to float. It measures the area that
//    the transforms give the shape in the world.
// 2. From the area, the light's terms and the instance's tilt factor,
//    AddEmitters computes the emitter's light and its power.
// 3. FinishEmitters turns the powers of all the emitters into running sums.

#include "umbra/light/emitter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>

#include "umbra/core/quantity.h"
#include "umbra/device/color.h"
#include "umbra/device/colorimetry.h"
#include "umbra/device/emission.h"
#include "umbra/device/instance.h"
#include "umbra/device/light.h"
#include "umbra/light/light_shapes.h"
#include "umbra/light/shape_sampling.h"
#include "umbra/math/plane.h"
#include "umbra/math/reach.h"
#include "umbra/math/transform.h"
#include "umbra/math/trigonometry.h"
#include "umbra/sampling/discrete_choice.h"
#include "umbra/spectrum/blackbody.h"

namespace umbra::light {
namespace {

// Returns the area, in m², of `shape` placed by `to_world`. The area is the
// shape's own area times the mean factor by which the transform grows its
// pieces. WorldArea takes that factor at the midpoints of a grid over the
// shape. A rect and a disk need one midpoint. The area is 0 for a shape
// without an area.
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
      sum += static_cast<double>(math::AreaScale(to_world, sample.normal));
    }
  }
  return sum / static_cast<double>(points * points) *
         static_cast<double>(AreaOf(shape));
}

// Returns I 2ᴱ m: the factor by which the light's intensity, exposure and IES
// profile multiply its color.
double LuminanceOf(const device::Light& light) {
  const double mean_of_profile =
      light.ies_profile.has_value() && light.ies_profile->normalization !=
                                           device::Normalization::kNormalized
          ? static_cast<double>(light.ies_profile->power)
          : 1.0;
  return static_cast<double>(light.intensity) *
         std::exp2(static_cast<double>(light.exposure)) * mean_of_profile;
}

// Returns `color` times `luminance`, as an emitter holds it. Each channel lies
// within [0, kBrightest]. A channel that is NaN or negative becomes 0.
device::Color Scaled(const device::Color& color, double luminance) {
  const auto scaled = [luminance](float channel) {
    const double light = static_cast<double>(channel) * luminance;
    return light > 0.0 ? static_cast<float>(
                             std::min(light, static_cast<double>(kBrightest)))
                       : 0.0F;
  };
  const auto& [red, green, blue] = color.rgb;
  return {.rgb = {scaled(red), scaled(green), scaled(blue)}};
}

// Returns the cosine of the half-angle `angle` of a light's cone. Returns
// kNoCone for an angle of π or more, which leaves no direction out.
float ConeCosineOf(core::Radians<float> angle) {
  return angle < core::Radians<float>(std::numbers::pi_v<float>)
             ? math::Cos(angle)
             : kNoCone;
}

// Returns f, the part of the light of `emitter` that its cone lets through.
double ThroughCone(const Emitter& emitter) {
  const auto cosine = static_cast<double>(std::max(emitter.cone_cosine, -1.0F));
  if (emitter.shape.kind == LightShapeKind::kSphere ||
      emitter.shape.kind == LightShapeKind::kCylinder) {
    return 0.5 * (1.0 - cosine);
  }
  return cosine > 0.0 ? 1.0 - (cosine * cosine) : 1.0;
}

// Places `emitter` where `instance` is, and appends its transforms to those of
// `arrays`. Widens the emitter's reach to hold each placement. Returns its area
// in the world, in m², as the mean over its motion samples.
double Place(const device::LightInstance& instance, Emitter& emitter,
             EmitterArrays& arrays) {
  emitter.first_placement =
      static_cast<std::uint32_t>(arrays.placements.size());
  emitter.placements = static_cast<std::uint32_t>(instance.to_world.size());
  double area = 0.0;
  for (const auto& transform : instance.to_world) {
    const Placement to_world(transform);
    arrays.placements.push_back(to_world);
    area += WorldArea(emitter.shape, to_world);
    emitter.reach =
        Larger(emitter.reach, math::ReachOf(BoundsOf(emitter.shape), to_world));
  }
  return area / static_cast<double>(instance.to_world.size());
}

// Returns Φ = π Y A f, the power of `emitter`, whose area in the world is
// `area` m². Returns 0 when the result is not finite, as for a light whose size
// overflows.
double PowerOf(const Emitter& emitter, double area) {
  const double luminance = std::max(
      0.0, static_cast<double>(std::get<1>(device::ToXyz(emitter.light).xyz)));
  const double power =
      std::numbers::pi * luminance * area * ThroughCone(emitter);
  return std::isfinite(power) ? power : 0.0;
}

}  // namespace

void AddEmitters(const device::Light& light, EmitterArrays& arrays) {
  const std::optional<LightShape> shape = ShapeOf(light.shape);
  if (!shape.has_value()) {
    return;
  }
  const Emitter common{
      .shape = *shape,
      .light = light.color,
      .blackbody = light.color_temperature.has_value()
                       ? spectrum::BlackbodyOf(*light.color_temperature)
                       : spectrum::Blackbody(),
      .cone_cosine = ConeCosineOf(light.cone_angle),
      .reach = {},
  };
  const double luminance = LuminanceOf(light);
  auto tilt = light.tilt_factors.begin();
  for (const device::LightInstance& instance : light.instances) {
    Emitter emitter = common;
    const double area = Place(instance, emitter, arrays);
    double scale = luminance;
    if (tilt != light.tilt_factors.end()) {
      scale *= static_cast<double>(*tilt);
      ++tilt;
    }
    if (light.normalization == device::Normalization::kNormalized) {
      // A light of no area emits nothing, rather than a division by 0.
      scale = area > 0.0 ? scale / area : 0.0;
    }
    emitter.light = Scaled(light.color, scale);
    arrays.emitters.push_back(emitter);
    arrays.powers.push_back(PowerOf(emitter, area));
  }
}

void FinishEmitters(EmitterArrays& arrays) {
  arrays.cumulative = sampling::CumulativeOf(arrays.powers);
}

}  // namespace umbra::light
