// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file converts a mesh, as Hydra gives it, into its host copy. The host
// copy is triangulated, wound one way, and in meters. Its primvars are at the
// rates devices take (docs/adr/0012-umbra-is-a-hydra-renderer.md).
//
// A polygon mesh. A UsdGeomMesh is a list of points and a list of faces.
// Each face is a polygon of three or more points. faceVertexCounts gives
// each face's count of vertices. faceVertexIndices gives the point at each
// face-vertex, face after face. A face-vertex is one corner of one face. A
// point shared by k faces is k face-vertices. Faces listed as holes are not
// rendered.
//
// Triangulation. Embree and OptiX intersect triangles, so umbra cuts every
// face into triangles. A face of n points v₀ … vₙ₋₁ becomes a fan of n − 2
// triangles that share v₀:
//
//   (v₀, vᵢ, vᵢ₊₁),  i = 1 … n − 2
//
// A fan covers a convex polygon exactly. It covers a concave or non-planar
// polygon only approximately, and its triangles may fold over each other.
// Each triangle remembers its source face, the index of the face it comes
// from.
//
// Winding. The order of a triangle's points fixes which way it faces. Its
// geometric normal is
//
//   Ng = (p₁ − p₀) × (p₂ − p₀)
//
// Ng points toward an eye that sees p₀, p₁, p₂ counterclockwise (the
// right-hand rule). USD's orientation says which way a face's points go,
// seen from its front. rightHanded, the default, is counterclockwise.
// leftHanded is clockwise. umbra winds every triangle counterclockwise from
// the front. It swaps vᵢ and vᵢ₊₁ in a leftHanded mesh's fans. Devices then
// find the front by the right-hand rule alone. A single-sided mesh is seen
// from its front only.
//
// Primvars and their rates. A primvar is a named value on the surface, such
// as texture coordinates, colors or normals. Its interpolation says how many
// values it has and how it varies between them. umbra maps UsdGeom's five
// interpolations to the rates devices read
// (include/umbra/contract/prim/primvar.h):
//
//   interpolation  values                          rate
//   constant       one for the whole mesh          kConstant
//   uniform        one per face, for its triangles kPerFace
//   vertex         one per point                   kPerVertex
//   varying        one per point                   kPerVertex
//   faceVarying    one per face-vertex             kPerCorner
//
// A vertex primvar is interpolated across each triangle by its barycentric
// coordinates. On a polygon mesh, a varying primvar interpolates as a vertex
// primvar does. A faceVarying primvar may differ on either side of an edge,
// as at a seam in the texture coordinates. Its rate holds three indices per
// triangle into the values.
//
// An indexed primvar gives distinct values and an index per element. umbra
// resolves the indices into elements. A faceVarying primvar is the
// exception: its indices become the indices per corner. On a subdivision
// surface, vertex and varying differ. Vertex values are smoothed as the
// points are. Varying values vary linearly over each face
// (include/umbra/render/frontend/subdivision/subdivision.h).
//
// Normals. A polygon mesh's shading normal is its authored `normals` primvar,
// when it has a usable one. Otherwise umbra computes smooth normals per
// point, over the triangles around p:
//
//   N(p) = normalize(Σ (p₁ − p₀) × (p₂ − p₀))
//
// The cross product's length is twice its triangle's area. So larger
// triangles weigh more. A fan's triangles add up to their face's normal,
// weighted by its area. A subdivision surface's normals are its limit
// surface's.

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
// primvars include the normals when they are authored.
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
  // Whether the mesh is seen from its back as well as its front.
  scene::Sidedness sidedness = scene::Sidedness::kSingleSided;
};

// Whether a mesh's topology asks for subdivision: a subdivisionScheme that is
// neither none nor empty. Such a mesh stands for its limit surface.
// RefineMesh converts it.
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

// The count of `points`, a mesh's points at one time. Fails beyond the 2³²
// points that devices index in 32 bits.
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
