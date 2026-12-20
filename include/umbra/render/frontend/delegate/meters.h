// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversion of the stage's lengths into meters. Meters are the unit of
// every length in the host copies and in render data. The render delegate
// reads the stage's `metersPerUnit` once, as a MetersPerUnit, and scales
// what it syncs by it. This file is the one place that scale is applied.
//
// A USD stage measures lengths in units of its own choosing. Its
// `metersPerUnit` metadata, k, says how many meters one unit is: 0.01 for a
// stage in centimeters, 1 for meters. umbra converts at the Hydra boundary
// and computes in meters past it. Then a light's radius, a camera's focus
// distance and a mesh's points agree whatever the stage's unit. A length ℓ
// in units is k·ℓ in meters. Points, radii, focal lengths and distances
// scale by k. Angles, normals, directions and texture coordinates do not.
//
// A transform scales only its translation. Transforms are affine, for row
// vectors (see include/umbra/base/math/transform.h). A point p maps to
//
//   p L + t
//
// with L the 3 × 3 linear part, unitless, and t the translation, in units.
// The object-space points are already scaled: p_m = k·p. The world-space
// point in meters is then
//
//   k·(p L + t) = p_m L + k·t
//
// So a transform in meters keeps its linear part and scales only its
// translation by k. Scaling the whole matrix would scale an object twice.
//
// k is meters per scene unit, a quantity of its own. It is no length, and no
// number without unit: a length in units times k is a length in meters.

#pragma once

#include <array>
#include <span>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// The stage's own unit of length, `metersPerUnit` meters long. Hydra gives
// every length in it. Only the render delegate's reads use it.
struct SceneUnit {
  static constexpr base::quantity::UnitScaling kScaling =
      base::quantity::UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "units";
};

// A length in the stage's units.
template <typename T>
using SceneUnits = base::quantity::Quantity<SceneUnit, T>;

// The unit of the stage's scale: meters per scene unit.
struct MeterPerSceneUnit {
  static constexpr base::quantity::UnitScaling kScaling =
      base::quantity::UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "m/unit";
};

// k, how many meters one of the stage's units is: the stage's
// `metersPerUnit`, positive. 0.01 for a stage in centimeters, 1 for meters.
using MetersPerUnit = base::quantity::Quantity<MeterPerSceneUnit, double>;

// `length`, as Hydra gives it, in meters: k·ℓ, computed in double.
[[nodiscard]] constexpr base::quantity::Meters<double> ToMeters(
    SceneUnits<float> length, MetersPerUnit meters_per_unit) {
  return base::quantity::Meters<double>(static_cast<double>(length.Value()) *
                                        meters_per_unit.Value());
}

// `point`, given in the stage's units as Hydra gives a mesh's points, in
// meters: k·p, computed in float.
[[nodiscard]] constexpr base::math::Pointf<base::math::Object> PointInMeters(
    const base::math::Pointf<base::math::Object>& point,
    MetersPerUnit meters_per_unit) {
  const auto scale = static_cast<float>(meters_per_unit.Value());
  return {point.x() * scale, point.y() * scale, point.z() * scale};
}

// The motion samples of a transform from `Space` to the world, converted
// one for one from the stage's units to meters. Each translation, the first
// three numbers of the last row, is multiplied by `meters_per_unit` (k
// above). The linear part and last column stay. Each result maps points in
// meters to points in meters. It allocates the copy it returns. The render
// delegate calls it in the sync, never in the hot path.
template <typename Space>
[[nodiscard]] scene::HostBuffer<
    base::math::Transformd<Space, base::math::World>>
TransformsInMeters(
    std::span<const base::math::Transformd<Space, base::math::World>>
        transforms,
    MetersPerUnit meters_per_unit) {
  scene::HostBuffer<base::math::Transformd<Space, base::math::World>> converted;
  converted.reserve(transforms.size());
  for (const base::math::Transformd<Space, base::math::World>& transform :
       transforms) {
    std::array<double, 16> numbers = base::math::RowMajor<double>(transform);
    for (double& component : std::span(numbers).subspan<12, 3>()) {
      component *= meters_per_unit.Value();
    }
    converted.push_back(TransformOfRows<Space, base::math::World>(numbers));
  }
  return converted;
}

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
