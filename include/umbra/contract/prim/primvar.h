// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A primvar, as a device receives it: values that vary over the surface of a
// mesh, such as a color, or the place in an image where each point takes its
// texture from. include/umbra/render/frontend/delegate/mesh.h explains
// primvars, and how a value is found between the corners of a triangle.
//
// The problem. A mesh may have one color, or one per point, or one per face.
// Each color is three numbers, and each place in an image is two. A device
// needs one form for all of these, in arrays that it can copy without looking
// inside.
//
// The solution. The numbers lie one after another in one array. Two members say
// how to read it: how many numbers make a value, its components, and which part
// of the mesh each value belongs to, its rate. For example, a color for each of
// two faces, red and then blue, has 3 components and the rate kPerFace:
//
//   floats   1  0  0  0  0  1
//            └──┬──┘  └──┬──┘
//             face 0   face 1
//
// Corners. At the rate kPerCorner, each corner of each triangle has a value.
// Many corners share one, so each value is held once, and `indices` says which
// value each corner takes. A square is cut into two triangles, and its four
// corners have four places in an image, of 2 components each:
//
//   floats    0 0   1 0   1 1   0 1
//   value      0     1     2     3
//
//   indices   0 1 2     0 2 3
//             1st       2nd triangle
//
// That is four values for six corners.
//
// The devices hold the primvars, and no device reads them as it renders. Each
// surface has the one color of its material
// (include/umbra/render/backend/material/base_color.h). The numbers follow the
// conventions of include/umbra/contract/prim/render_data.h.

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

// Which part of a mesh each value of a primvar belongs to.
// include/umbra/render/frontend/delegate/mesh.h explains the rates, how they
// come from the scene, and how faces are cut into triangles.
enum class PrimvarRate : std::uint8_t {
  // The same for the whole mesh: one value, or several that form an array.
  kConstant,
  // One value per face of the original mesh. Every triangle cut from the face
  // takes it.
  kPerFace,
  // One value per point, blended across each triangle.
  kPerVertex,
  // One value per corner of each triangle, found through Primvar::indices, and
  // blended across the triangle.
  kPerCorner,
};

// Is the tag of the components of a primvar's value: the numbers each value
// is made of, 1 for a scalar and 16 for a 4 × 4 matrix.
struct Component {
  using Rep = std::uint32_t;
};

// How many numbers make up each value of a primvar.
using ComponentCount = base::quantity::Count<Component>;

// A primvar: its numbers, and how to read them. The normals of a mesh have this
// form too, and so do the primvars of an instance.
struct Primvar {
  // Its name on the prim, without the "primvars:" namespace ("st",
  // "displayColor").
  std::string_view name;
  // Which part of the mesh each value belongs to.
  PrimvarRate rate = PrimvarRate::kConstant;
  // The components of each value: 1, 2, 3, 4, or 16 for a 4 × 4 matrix,
  // row-major.
  ComponentCount components{1};
  // The values, `components` numbers each, one after another. A primvar of
  // integers has them in `integers` instead. One of the two arrays is empty.
  std::span<const float> floats;
  // See floats.
  std::span<const std::int32_t> integers;
  // For each corner, the position of its value: three per triangle, in the
  // order of the triangle's points. Empty at every rate but kPerCorner.
  // NOLINTNEXTLINE(custom-umbra-unit-identity): prim data, as devices read it.
  std::span<const std::uint32_t> indices;

  // The number of values: the count of numbers divided by `components`. Six
  // floats of 3 components are 2 values. Cheap.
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
