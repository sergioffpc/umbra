// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Meshes, and how each one is converted into its host copy. This file owns what
// a mesh is as umbra renders it: its faces and triangles, which side is the
// front, the values that vary over its surface, and its normals.
//
// The problem. A scene may describe a mesh in many ways. Its faces may have
// three corners or thirty. Their corners may be listed in either direction. Its
// lengths may be in centimeters. A device takes one form only, so that the code
// that runs billions of times has one case. The conversion here brings every
// mesh into that form: triangles, listed one way, in meters
// (include/umbra/render/frontend/delegate/meters.h).
//
// Points and faces. A mesh is a list of points and a list of faces, each a
// polygon of three or more points. A face names its points by their index in
// the list, so faces that touch share their points. For example, two squares
// side by side have six points:
//
//   3 ───── 4 ───── 5      faceVertexCounts   4, 4
//   │       │       │      faceVertexIndices  0, 1, 4, 3,  1, 2, 5, 4
//   │   A   │   B   │
//   0 ───── 1 ───── 2
//
// faceVertexCounts says how many points each face has. faceVertexIndices lists
// them, face after face. Each entry of that list is a face-vertex: one corner
// of one face. The point 4 is one point and two face-vertices, the third corner
// of A and the fourth corner of B. A face may also be listed as a hole, and is
// then not rendered.
//
// Triangulation. Embree and OptiX, the libraries that find what a ray hits,
// take triangles. So each face is cut into a fan: triangles that all share the
// first point. A square gives two, and a face of n points gives n − 2:
//
//   v₃ ────── v₂
//   │  2nd  ╱ │       1st triangle: v₀, v₁, v₂
//   │    ╱    │       2nd triangle: v₀, v₂, v₃
//   │ ╱  1st  │
//   v₀ ────── v₁
//
// The fan is exact for a flat face without dents. For another it is an
// approximation, and its triangles may fold over each other. Each triangle
// remembers the index of the face it was cut from, its source face. The colors
// and materials that are given per face are found by it.
//
// The front. A sheet has two sides, and a scene may ask for only the front to
// be seen. The order of the points says which side that is. Seen from the
// front, they go around counterclockwise:
//
//        p₂                          p₁
//       ╱  ╲                        ╱  ╲
//      ╱    ╲   the front          ╱    ╲   the back
//    p₀ ──── p₁                  p₀ ──── p₂
//
// A mesh whose orientation is leftHanded lists them clockwise. umbra swaps the
// last two points of each of its triangles, so on a device every triangle is
// counterclockwise. USD says of each mesh whether its back is to be seen too
// (doubleSided). The devices hold the answer, and none reads it as it renders.
// So every mesh is seen from both sides
// (include/umbra/contract/prim/prototype.h).
//
// The normal of a triangle is the direction straight out of its front. The
// cross product of two edges points that way
// (include/umbra/base/math/values.h):
//
//   Ng = (p₁ − p₀) × (p₂ − p₀)
//
// Primvars. A mesh carries values that vary over its surface, such as colors,
// or the position in an image that each point takes its texture from. USD calls
// each one a primvar. Its interpolation says how many values it has, and what
// lies between them. umbra turns it into the rate that devices read
// (include/umbra/contract/prim/primvar.h):
//
//   interpolation   values                          rate
//   constant        one for the whole mesh          kConstant
//   uniform         one per face, for its triangles kPerFace
//   vertex          one per point                   kPerVertex
//   varying         one per point                   kPerVertex
//   faceVarying     one per face-vertex             kPerCorner
//
// - With one value per point, the faces around a point agree there, and the
//   value changes smoothly across the mesh.
// - With one value per face-vertex, they may differ. A texture has a seam where
//   the image was cut, and there the two faces of an edge take their colors
//   from different parts of it.
// - A vertex and a varying primvar differ only on a subdivision surface. Vertex
//   values are smoothed along with the points, and varying values change
//   linearly over each face
//   (include/umbra/render/frontend/subdivision/subdivision.h).
//
// Within a triangle, a value is a mix of those at the three corners. The nearer
// a corner, the more it counts. The three weights of a place are its
// barycentric coordinates, and add up to 1. Take corners with the values 0, 10
// and 40. At the center each weight is ⅓, and the value is 16.7. Halfway
// between the first two, the weights are ½, ½ and 0, and the value is 5.
//
// A primvar may also be indexed: it lists each distinct value once, and an
// index for each face, point or face-vertex. umbra replaces the indices by the
// values, except for a faceVarying primvar. That one keeps them, as three
// indices per triangle.
//
// Smooth normals. A ball made of triangles would look like a cut gem if each
// triangle were shaded by its own normal. So a mesh has a shading normal at
// each point, mixed across each triangle like any other value. Light then
// changes smoothly from one triangle to the next. umbra takes the normals that
// the scene gives, if they are usable. Otherwise it computes the normal of a
// point p, by adding up the cross products of all the triangles around p and
// scaling the sum to length 1:
//
//   N(p) = normalize(Σ (p₁ − p₀) × (p₂ − p₀))
//
// The length of a cross product is twice its triangle's area. So large
// triangles count more. The triangles of a fan add up to the normal of their
// face, weighted by its area. A subdivision surface takes the normals of its
// smooth surface instead.

#pragma once

#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/pxOsd/subdivTags.h>
#include <pxr/pxr.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/primvar.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// A mesh, as Hydra gives it: its topology, its points and its primvars. The
// topology is how the faces connect the points, without where the points are.
// The primvars include the normals when they are authored.
struct SourceMesh {
  // The path of the mesh's prim, for messages.
  std::string path;
  // The faces, holes, orientation and subdivision scheme.
  pxr::HdMeshTopology topology;
  // The creases, corners and interpolation rules, for subdivision.
  pxr::PxOsdSubdivTags subdiv_tags;
  // The points at the frame, in the stage's units, in object space. They are
  // point3f[] when valid.
  pxr::VtValue points;
  // The motion samples of the points when they move within the shutter, each
  // as long as `points`. They are floats, as Hydra gives them. Empty when
  // the points do not move.
  std::vector<std::vector<base::math::Pointf<base::math::Object>>> point_motion;
  // Every primvar of every interpolation, `points` and `normals` included.
  std::vector<SourcePrimvar> primvars;
  // Whether the scene asks for the back of the mesh to be seen too.
  scene::Sidedness sidedness = scene::Sidedness::kSingleSided;
};

// Whether a mesh's topology asks for subdivision: a subdivisionScheme that is
// neither none nor empty. Such a mesh stands for a smooth surface, its limit
// surface (include/umbra/render/frontend/subdivision/subdivision.h). RefineMesh
// converts it.
[[nodiscard]] bool IsSubdivided(const pxr::HdMeshTopology& topology);

// Where the normals of a mesh's host copy come from.
enum class NormalsSource : std::uint8_t {
  // The normals are the mesh's authored normals.
  kAuthored,
  // The normals are computed from the points, and change with them.
  kComputed,
};

// A mesh's host copy, and where its normals come from.
struct ConvertedMesh {
  // In meters, triangulated and wound counterclockwise.
  scene::Mesh mesh;
  // kComputed tells the prim to recompute normals when only the points
  // change.
  NormalsSource normals = NormalsSource::kAuthored;
  // The longest edge on screen of the triangles of a subdivided mesh,
  // measured as the dicing rate is. 0 for any other mesh.
  subdivision::Pixels<double> longest_edge{0.0};
  // How a subdivided mesh was refined. Zeros for any other mesh.
  subdivision::RefineStatistics refine{
      .faces = {},
      .cage_triangles = {},
      .min_edge_rate = {},
      .max_edge_rate = {},
      .rounds = {},
  };
};

// Converts `source` into its host copy, with its lengths scaled by
// `meters_per_unit`. In the host copy:
// - the polygons, except holes, are fanned into triangles;
// - the triangles are wound counterclockwise, and leftHanded ones flipped;
// - the points are one array per motion sample;
// - numeric primvars are at the rates devices take, and the others are
//   dropped with a debug message;
// - authored normals are kept, unless the mesh asks for subdivision;
// - without them, smooth normals are computed from the points at the frame.
//
// Fails with the reason the mesh is invalid:
// - points that are not point3f[];
// - a face of fewer than three vertices;
// - counts that do not add up to the indices;
// - an index out of range;
// - a primvar whose size does not match its interpolation.
[[nodiscard]] std::expected<ConvertedMesh, std::string> ConvertMesh(
    const SourceMesh& source, MetersPerUnit meters_per_unit);

// The points of a mesh, with their lengths scaled by `meters_per_unit`, one
// array per motion sample. When the points move within the shutter, they
// are those of `motion`, each as long as `points`. Otherwise they are
// `points`, at the frame. Fails when `points` are not point3f[].
[[nodiscard]] std::expected<std::vector<scene::HostBuffer<scene::Float3>>,
                            std::string>
ConvertPoints(
    const pxr::VtValue& points,
    std::span<const std::vector<base::math::Pointf<base::math::Object>>> motion,
    MetersPerUnit meters_per_unit);

// A polygon mesh's topology, checked.
struct Polygons {
  // The vertices of each face, 3 or more. They add up to the size of
  // `indices`.
  scene::HostBuffer<std::uint32_t> face_vertex_counts;
  // The point of each face-vertex.
  std::vector<std::uint32_t> indices;
};

// The count of `points`, a mesh's points at one time. Fails for more points
// than 32 bits count, 2³² − 1.
[[nodiscard]] std::expected<contract::prim::PointCount, std::string>
CountPoints(std::span<const scene::Float3> points);

// The count of the faces whose vertices `face_vertex_counts` counts, one
// each. CheckTopology has checked that they fit 32 bits.
[[nodiscard]] contract::prim::FaceCount FacesOf(
    std::span<const std::uint32_t> face_vertex_counts);

// Checks the topology of a mesh of `point_count` points. It checks the
// counts, and that the count of face-vertices fits the uint32 indices
// devices take. It checks that every face-vertex index names a point.
[[nodiscard]] std::expected<Polygons, std::string> CheckTopology(
    const pxr::HdMeshTopology& topology,
    contract::prim::PointCount point_count);

// The faces of a mesh of `face_count` faces that are holes: those of `holes`
// in range, in their order. Indices out of range are ignored, and do not
// fail the mesh.
[[nodiscard]] std::vector<std::uint32_t> HolesOf(
    const pxr::VtIntArray& holes, contract::prim::FaceCount face_count);

// The points of a mesh at the frame, in meters. Fails unless they are
// point3f[], the type UsdGeomMesh gives them.
[[nodiscard]] std::expected<scene::HostBuffer<scene::Float3>, std::string>
PointsInMeters(const pxr::VtValue& value, MetersPerUnit meters_per_unit);

// The motion samples of the points of a mesh, `motion`, each in meters.
[[nodiscard]] std::vector<scene::HostBuffer<scene::Float3>> MotionInMeters(
    std::span<const std::vector<base::math::Pointf<base::math::Object>>> motion,
    MetersPerUnit meters_per_unit);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
