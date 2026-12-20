// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A prototype: a triangle mesh held once, in its object space, with the
// instances that place it.
//
// Read in the units and conventions of render data: see
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/emission.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/primvar.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// Is the tag of a mesh's points. Point 0 is the first of each array of
// Prototype::points.
struct MeshPoint {
  using Rep = std::uint32_t;
};

// Is the tag of a mesh's source faces, the polygons its triangles are cut
// from. Face 0 is the first of Prototype::face_vertex_counts.
struct SourceFace {
  using Rep = std::uint32_t;
};

// Is the tag of a mesh's triangles. Triangle 0 is the first of
// Prototype::triangles.
struct MeshTriangle {
  using Rep = std::uint32_t;
};

// A point's position among its mesh's points.
using PointIndex = base::quantity::Index<MeshPoint>;
// A triangle's position among its mesh's triangles.
using TriangleIndex = base::quantity::Index<MeshTriangle>;
// How many points a mesh has.
using PointCount = base::quantity::Count<MeshPoint>;
// How many source faces a mesh has.
using FaceCount = base::quantity::Count<SourceFace>;

// A point of a mesh, at the 16-byte stride that Embree and OptiX read. It is
// the point's value, then a float of padding.
struct alignas(16) Float3 {
  // The point, in meters.
  base::math::Pointf<base::math::Object> value;
  // Never read. It is 0, so that two equal points compare equal byte for
  // byte.
  float padding = 0.0F;
};
static_assert(sizeof(Float3) == 16);
static_assert(offsetof(Float3, value) == 0);
static_assert(offsetof(Float3, padding) == 3 * sizeof(float));

// The members of a point, in order (see include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Float3& point) {
  const auto& [value, padding] = point;
  return std::tie(value, padding);
}

// A triangle, as the indices of its three points into its mesh's points,
// in counterclockwise order seen from its front.
using Triangle = std::array<std::uint32_t, 3>;

// Whether the back of a mesh's triangles is seen.
enum class Sidedness : std::uint8_t {
  // Only from their front, the side their geometric normal points to. A ray
  // that meets a triangle from behind passes through it.
  kSingleSided,
  // From both sides.
  kDoubleSided,
};

// A triangle mesh, held once in its object space, with the instances that
// place it. A mesh that is not instanced has one instance. Otherwise it has
// one for each instance of every instancer above it, with nested instancers
// flattened. Its triangles all wind counterclockwise seen from their front.
// The front is the side their geometric normal points to, by the right-hand
// rule.
struct Prototype {
  // Its id among the prototypes.
  PrototypeId id{};
  // The path of its prim ("/World/Car/Body").
  std::string_view path;
  // The positions of its points, one array per motion sample. The arrays are
  // all the same length. There is more than one only when the points move.
  std::span<const std::span<const Float3>> points;
  // Its triangles, indices into each array of points.
  std::span<const Triangle> triangles;
  // The source face of each triangle: an index into face_vertex_counts.
  std::span<const std::uint32_t> source_faces;
  // The number of vertices of each of the mesh's original polygons, in
  // order, holes included.
  std::span<const std::uint32_t> face_vertex_counts;
  // Unit normals, three components, at any rate but kConstant.
  Primvar normals;
  // Its other primvars, by name.
  std::span<const Primvar> primvars;
  // Whether rays see the back of its triangles.
  Sidedness sidedness = Sidedness::kSingleSided;
  // Its materials: its own first, then those of its GeomSubsets bound to
  // one.
  std::span<const MaterialId> materials;
  // The material of each triangle, an index into `materials`. It is empty when
  // every triangle has materials[0].
  std::span<const std::uint32_t> triangle_materials;
  // At least one.
  std::span<const Instance> instances;
  // The light its surface emits. None for a mesh that is not a mesh light.
  std::optional<Emission> emission;
};

// The members of a prototype, in order (see
// include/umbra/contract/prim/members.h).
// NOLINTNEXTLINE(readability-function-size): a name per member, thirteen.
[[nodiscard]] inline auto Members(const Prototype& prototype) {
  const auto& [id, path, points, triangles, source_faces, face_vertex_counts,
               normals, primvars, sidedness, materials, triangle_materials,
               instances, emission] = prototype;
  return std::tie(id, path, points, triangles, source_faces, face_vertex_counts,
                  normals, primvars, sidedness, materials, triangle_materials,
                  instances, emission);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
