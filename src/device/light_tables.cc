// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tables of the lights. See include/umbra/device/light_tables.h for
// what they hold and how a distant light is normalized.
//
// How:
//
// 1. HeldEmissionOf takes the kind of emission from the light's shape, the
//    luminance intensity · 2ᴱ · color, the cone's cosine and, for a
//    distant light, its cone and normalization; and each instance's motion
//    samples, in float.
// 2. ResetTables sizes the table by light id, every entry kNone.
// 3. AddToTables writes a light's emission at its id, pointing to its
//    instances, which it appends, their keys pointing to the keys it
//    appends after those already laid out.

#include "umbra/device/light_tables.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/device/direct_light.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/render_data.h"

namespace umbra::device {
namespace {

// cos of a cone of half-angle `degrees` around -Z; -1, every direction,
// from 180° on.
float CosOfCone(float degrees) {
  if (degrees >= 180.0F) {
    return -1.0F;
  }
  return std::cos(degrees * std::numbers::pi_v<float> / 180.0F);
}

// What a distant light of angular diameter `angle`, in degrees, and of
// luminance emission.radiance emits within its cone: its cos θ_max, and
// its radiance, divided by its normalization factor when `normalization`
// says so; its illuminance when its cone is a single direction.
void SetDistant(double angle, Normalization normalization,
                LightEmission& emission) {
  const double half = std::fmin(
      std::fmax(0.5 * angle * std::numbers::pi / 180.0, 0.0), std::numbers::pi);
  emission.kind = EmissionKind::kDistant;
  if (half == 0.0) {
    emission.cos_max = 1.0F;
    return;
  }
  emission.cos_max = static_cast<float>(std::cos(half));
  if (normalization != Normalization::kNormalized) {
    return;
  }
  const double sin_squared = std::sin(half) * std::sin(half);
  const double factor = half <= std::numbers::pi / 2.0
                            ? std::numbers::pi * sin_squared
                            : (2.0 - sin_squared) * std::numbers::pi;
  emission.radiance /= static_cast<float>(factor);
}

}  // namespace

HeldEmission HeldEmissionOf(const Light& light) {
  HeldEmission held;
  LightEmission& emission = held.emission;
  const float scale = light.intensity * std::exp2(light.exposure);
  emission.radiance =
      scale * Imath::V3f(light.color.rgb.at(0), light.color.rgb.at(1),
                         light.color.rgb.at(2));
  if (const std::optional<LightShape> shape = ShapeOf(light.shape)) {
    emission.kind = EmissionKind::kArea;
    emission.shape = *shape;
    emission.normalization = light.normalization;
    emission.cos_cone = CosOfCone(light.cone_angle);
  } else if (const auto* distant = std::get_if<Light::Distant>(&light.shape)) {
    SetDistant(distant->angle, light.normalization, emission);
  } else if (std::holds_alternative<Light::Dome>(light.shape)) {
    emission.kind = EmissionKind::kDome;
  } else {
    // A portal emits nothing.
    return held;
  }
  for (const Instance& instance : light.instances) {
    held.instances.push_back({
        .first = static_cast<std::uint32_t>(held.keys.size()),
        .count = static_cast<std::uint32_t>(instance.object_to_world.size()),
    });
    for (const Imath::M44d& key : instance.object_to_world) {
      held.keys.emplace_back(key);
    }
  }
  return held;
}

SceneLights LightTables::View() const {
  return {.lights = lights, .instances = instances, .keys = keys};
}

void ResetTables(LightTables& tables, std::uint32_t count) {
  tables.lights.assign(count, LightEmission{});
  tables.instances.clear();
  tables.keys.clear();
}

void AddToTables(LightId light, const HeldEmission& held, LightTables& tables) {
  const auto index = std::to_underlying(light);
  if (index >= tables.lights.size()) {
    return;
  }
  LightEmission emission = held.emission;
  emission.first_instance = static_cast<std::uint32_t>(tables.instances.size());
  emission.instance_count = static_cast<std::uint32_t>(held.instances.size());
  const auto keys = static_cast<std::uint32_t>(tables.keys.size());
  for (const LightInstance& instance : held.instances) {
    tables.instances.push_back(
        {.first = keys + instance.first, .count = instance.count});
  }
  tables.keys.insert(tables.keys.end(), held.keys.begin(), held.keys.end());
  tables.lights.at(index) = std::move(emission);
}

}  // namespace umbra::device
