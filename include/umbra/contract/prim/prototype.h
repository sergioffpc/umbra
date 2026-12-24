// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A prototype, as a device receives it: a mesh of triangles, held once, with
// the instances that show it in the world. A forest of one kind of tree is one
// prototype with many instances
// (include/umbra/render/frontend/delegate/instancer.h).
// include/umbra/render/frontend/delegate/mesh.h explains what a mesh is: faces
// and triangles, which side is the front, and normals.
//
// How the arrays fit together. Take a mesh of two square faces side by side, A
// and B. It has six points, and each face is cut into two triangles:
//
//   3 ───── 4 ───── 5
//   │     ╱ │     ╱ │
//   │   ╱   │   ╱   │
//   │ ╱  A  │ ╱  B  │
//   0 ───── 1 ───── 2
//
//   points               the places of points 0 to 5
//   triangles            0 1 4    0 4 3    1 2 5    1 5 4
//   source_faces         0        0        1        1
//   triangle_materials   0        0        1        1
//   face_vertex_counts   4  4
//
// - A triangle names its three points by their positions in `points`.
// - source_faces says which face each triangle was cut from: 0 for A, 1 for B.
// - face_vertex_counts says how many corners each face had. It has one entry
//   per face, and the other three have one per triangle.
// - triangle_materials says which of the mesh's materials each triangle has.
//   With the materials {7, 3}, A is made of material 7, and B of material 3.
//
// A mesh whose points move while the shutter is open has several arrays of
// points, one per motion sample. They all hold the same points at different
// times, so one list of triangles serves them all.
//
// What the devices use. Every device traces the triangles, and colors each by
// its material. A device also holds the normals, the other primvars, the
// sidedness and the emission, and reads none of them as it renders. So a
// triangle is shaded by its own flat normal, and looks the same from both
// sides.
//
// The numbers follow the conventions of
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

// A point of a mesh, and 4 bytes of padding that make it 16 bytes long. Embree
// loads a point as 16 bytes at once, so the last point of an array needs the
// padding too (rtcSetSharedGeometryBuffer in Embree's documentation).
struct alignas(16) Float3 {
  // The point, in meters, in object space.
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

// A triangle: the positions of its three points among its mesh's points. Seen
// from the front, they go around counterclockwise.
using Triangle = std::array<std::uint32_t, 3>;

// Whether the scene wants the back of a mesh to be seen. The devices hold it,
// and do not follow it: a ray meets a triangle from either side.
enum class Sidedness : std::uint8_t {
  // Only the front is to be seen.
  kSingleSided,
  // Both sides are to be seen.
  kDoubleSided,
};

// A triangle mesh, held once, in its own object space, with the instances that
// place it. A mesh that the scene shows once has one instance. A lamp that
// stands twice on each of 10 lampposts has 20: the list is flat, whatever the
// nesting in the scene.
struct Prototype {
  // Its id among the prototypes.
  PrototypeId id{};
  // The path of its prim ("/World/Car/Body").
  std::string_view path;
  // The places of its points, one array per motion sample. The arrays all have
  // the same length. There is more than one only when the points move.
  std::span<const std::span<const Float3>> points;
  // Its triangles. They index every array of points alike.
  std::span<const Triangle> triangles;
  // The face that each triangle was cut from, as a position in
  // face_vertex_counts.
  std::span<const std::uint32_t> source_faces;
  // The number of corners of each face of the original mesh. A face that the
  // scene lists as a hole is counted here, and has no triangles.
  std::span<const std::uint32_t> face_vertex_counts;
  // The shading normals, which make a surface look smooth. Each is a direction
  // of length 1, in three components, at any rate but kConstant.
  Primvar normals;
  // Its other primvars, by name.
  std::span<const Primvar> primvars;
  // Whether the back of its triangles is to be seen.
  Sidedness sidedness = Sidedness::kSingleSided;
  // Its materials. Its own comes first. Those of its GeomSubsets follow, which
  // are groups of its faces that may have a material of their own.
  std::span<const MaterialId> materials;
  // The material of each triangle, as a position in `materials`. It is empty
  // when every triangle has materials[0].
  std::span<const std::uint32_t> triangle_materials;
  // The places where it is shown, at least one.
  std::span<const Instance> instances;
  // The light its surface emits. None for a mesh that emits nothing.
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
