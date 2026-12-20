// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A primvar: values given per point, per face, per corner or for the whole
// mesh.
//
// Read in the units and conventions of render data: see
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// How the values of a primvar map onto the triangles of a mesh. See
// include/umbra/render/frontend/delegate/mesh.h for the interpolation rates and
// triangulation.
enum class PrimvarRate : std::uint8_t {
  // One value, or one array, for the whole mesh.
  kConstant,
  // One value per source face, which each of its triangles takes.
  kPerFace,
  // One value per point, interpolated across each triangle.
  kPerVertex,
  // One value per triangle corner, through Primvar::indices, interpolated
  // across each triangle. Corners that share a value share its index.
  kPerCorner,
};

// Is the tag of the components of a primvar's value: the numbers each value
// is made of, 1 for a scalar and 16 for a 4 × 4 matrix.
struct Component {
  using Rep = std::uint32_t;
};

// How many numbers make up each value of a primvar.
using ComponentCount = base::quantity::Count<Component>;

// Values given per point, per face, per corner or for the whole mesh. A
// Primvar holds a mesh's normals, one of its primvars, or one of an
// instance's.
struct Primvar {
  // Its name on the prim, without the "primvars:" namespace ("st",
  // "displayColor").
  std::string_view name;
  // How its values map onto the triangles.
  PrimvarRate rate = PrimvarRate::kConstant;
  // The components of each value: 1, 2, 3, 4, or 16 for a 4 × 4 matrix,
  // row-major.
  ComponentCount components{1};
  // The values, `components` numbers each, one after another. They are in
  // `floats`, or in `integers` for a primvar of integers. The other is empty.
  std::span<const float> floats;
  // See floats.
  std::span<const std::int32_t> integers;
  // The index of a value for each corner, three per triangle, in the
  // triangle's order. Only kPerCorner uses them.
  // NOLINTNEXTLINE(umbra-unit-identity): prim data, as the devices read it.
  std::span<const std::uint32_t> indices;

  // The number of values: the length of whichever of floats and integers is
  // not empty, divided by `components`. Cheap.
  [[nodiscard]] std::size_t Count() const {
    // A primvar holds either floats or integers, `components` per value. A
    // primvar with no components holds no value.
    const std::size_t numbers = floats.size() + integers.size();
    return components == ComponentCount() ? 0 : numbers / components.Value();
  }
};

// The members of a primvar, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Primvar& primvar) {
  const auto& [name, rate, components, floats, integers, indices] = primvar;
  return std::tie(name, rate, components, floats, integers, indices);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
