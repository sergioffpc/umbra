// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversion of the stage's lengths into meters, the unit of every
// length in the host copies and in render data: the render delegate reads
// the stage's `metersPerUnit` once and scales what it syncs by it.
//
// A USD stage measures lengths in units of its own choosing; its
// `metersPerUnit` metadata, k, says how many meters one unit is (0.01 for a
// stage in centimeters, 1 for meters). umbra converts at the Hydra boundary
// and computes in meters past it, so that a light's radius, a camera's focus
// distance and a mesh's points agree whatever the stage's unit. A length ℓ
// in units is k ℓ in meters: points, radii, focal lengths and distances
// scale by k; angles, normals, directions and texture coordinates do not.
//
// A transform needs care. Transforms are affine, for row vectors
// (see include/umbra/math/transform.h): a point p maps to p L + t, with L
// the 3 × 3 linear part, which is unitless, and t the translation, in units.
// With the object-space points already scaled, p_m = k p, the world-space
// point in meters is k (p L + t) = p_m L + k t. So a transform in meters
// keeps its linear part and scales only its translation by k; scaling the
// whole matrix would scale an object twice.

#pragma once

#include <array>
#include <span>
#include <string_view>

#include "gf.h"
#include "host_copy.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The stage's own unit of length, `metersPerUnit` meters long: what Hydra
// gives every length in. It stands in the delegate's reads only.
struct SceneUnit {
  static constexpr core::UnitScaling kScaling = core::UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "units";
};

// A length in the stage's units.
template <typename T>
using SceneUnits = core::Quantity<SceneUnit, T>;

// `length`, as Hydra gives it, in meters: k ℓ, with k `meters_per_unit`,
// computed in double.
[[nodiscard]] constexpr core::Meters<double> ToMeters(SceneUnits<float> length,
                                                      double meters_per_unit) {
  return core::Meters<double>(static_cast<double>(length.Value()) *
                              meters_per_unit);
}

// The motion samples of a transform from `Space` to the world in the
// stage's units converted to meters, one for one: the translation of each,
// the first three numbers of its last row, is multiplied by
// `meters_per_unit` (k above), and its linear part and last column are
// kept, so it maps points in meters to points in meters. Allocates the copy
// it returns; the delegate calls it in the sync, never in the render's hot
// path.
template <typename Space>
[[nodiscard]] host::HostBuffer<math::Transformd<Space, math::World>>
TransformsInMeters(
    std::span<const math::Transformd<Space, math::World>> transforms,
    double meters_per_unit) {
  host::HostBuffer<math::Transformd<Space, math::World>> converted;
  converted.reserve(transforms.size());
  for (const math::Transformd<Space, math::World>& transform : transforms) {
    std::array<double, 16> numbers = math::RowMajor<double>(transform);
    for (double& component : std::span(numbers).subspan<12, 3>()) {
      component *= meters_per_unit;
    }
    converted.push_back(TransformOfRows<Space, math::World>(numbers));
  }
  return converted;
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
