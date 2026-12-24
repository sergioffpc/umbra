// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversion of a stage's lengths into meters. This file is the one place
// where the stage's scale is applied.
//
// The problem. A stage measures lengths in a unit of its own choosing. One
// stage may be in centimeters, and another in meters. A ball of radius 5 is
// then the size of a grapefruit in the first, and as large as a house in the
// second. The light that arrives from a lamp depends on real distances, so
// umbra needs to know which it is.
//
// The solution. The stage says how many meters its unit is, its metersPerUnit:
// 0.01 for centimeters. This file calls that number k. The render delegate
// converts each length as it reads it from Hydra, and computes in meters from
// there on:
//
//   length in meters = k · length in the stage's units
//
// For k = 0.01, the ball of radius 5 has a radius of 0.05 m. The points of a
// mesh, the radius of a lamp, and the focal length and focus distance of a
// camera all scale so. Angles, directions, normals and texture coordinates are
// no lengths, and stay.
//
// Transforms. A transform takes a point p from an object's own space to the
// world. It multiplies p by a 3 × 3 matrix L, which scales and turns, and adds
// a move t (include/umbra/base/math/transform.h):
//
//   p · L + t
//
// The points are already in meters. L has no unit: "twice as large" is the same
// in any unit. Only the move t is a length. So a transform scales its t by k,
// and keeps L. Scaling L too would apply k twice: the ball above would shrink
// to 0.0005 m.
//
// The types. k is meters per scene unit, a quantity of its own, MetersPerUnit.
// A length in the stage's units is a SceneUnits. The two types keep a length
// that is not yet converted from being used as one that is.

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

// k, how many meters one of the stage's units is: the stage's `metersPerUnit`,
// positive.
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
