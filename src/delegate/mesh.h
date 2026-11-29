// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A mesh as Hydra gives it, converted into its host copy: triangulated,
// wound one way, in meters, with its primvars at the rates devices take
// (docs/adr/0012-umbra-is-a-hydra-renderer.md).
//
// A polygon mesh. A UsdGeomMesh is a list of points and of faces: each face
// a polygon of three or more points, given by its count of vertices
// (faceVertexCounts) and the index of the point at each of its face-vertices
// (faceVertexIndices), face after face. A face-vertex is one corner of one
// face; a point shared by k faces is k face-vertices. Faces listed as holes
// are not rendered.
//
// Triangulation. Embree and OptiX intersect triangles, so umbra cuts every
// face into triangles: a face of n points v₀ … vₙ₋₁ becomes the fan
// (v₀, vᵢ, vᵢ₊₁), i = 1 … n − 2, n − 2 triangles sharing v₀. A fan covers a
// convex polygon exactly; a concave or non-planar one only approximately,
// its triangles possibly folding over each other. Each triangle remembers
// its source face, the index of the face it was cut from.
//
// Winding. The order of a triangle's points fixes which way it faces: its
// geometric normal is Ng = (p₁ − p₀) × (p₂ − p₀), which points towards an
// eye that sees p₀, p₁, p₂ counterclockwise (the right-hand rule). USD's
// orientation says whether a face's points go counterclockwise
// (rightHanded, the default) or clockwise (leftHanded) seen from its front.
// umbra winds every triangle counterclockwise from the front, swapping vᵢ
// and vᵢ₊₁ in a leftHanded mesh's fans, so that devices find the front by
// the right-hand rule alone; single-sided meshes are seen from it only.
//
// Primvars and their rates. A primvar is a named value on the surface
// (texture coordinates, colors, normals) with an interpolation that says
// how many values it has and how it varies between them. umbra takes
// UsdGeom's five as the rates devices read (see
// include/umbra/device/render_data.h):
//
//   constant     one value for the whole mesh: kConstant;
//   uniform      one per face, which each of its triangles takes: kPerFace;
//   vertex       one per point, interpolated across each triangle by its
//                barycentric coordinates: kPerVertex;
//   varying      one per point too; on a polygon mesh it interpolates as
//                vertex does: kPerVertex;
//   faceVarying  one per face-vertex, so that values may differ on either
//                side of an edge (a seam in the texture coordinates):
//                kPerCorner, three indices per triangle into the values.
//
// An indexed primvar gives distinct values and an index per element; umbra
// resolves the indices into elements, but for faceVarying, whose indices
// become the per-corner indices. On a subdivision surface vertex and
// varying differ: vertex values are smoothed as the points are, varying
// ones vary linearly over each face (see src/delegate/subdivision.h).
//
// Normals. The shading normal of a polygon mesh is its authored `normals`
// primvar when it has a usable one. Otherwise umbra computes smooth normals,
// per point: N(p) = normalize(Σ (p₁ − p₀) × (p₂ − p₀)) over the triangles
// around p. The cross product's length is twice its triangle's area, so
// larger triangles weigh more, and a fan's triangles add up to their face's
// normal weighted by its area. A subdivision surface's normals are its limit
// surface's.

#ifndef UMBRA_DELEGATE_MESH_H_
#define UMBRA_DELEGATE_MESH_H_

#include <Imath/ImathVec.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/pxOsd/subdivTags.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dicing.h"
#include "host_copy.h"
#include "subdivision.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// A primvar of a mesh, as Hydra gives it.
struct SourcePrimvar {
  // Its name without the `primvars:` namespace ("st", "displayColor").
  pxr::TfToken name;
  // Its interpolation, which RateOf maps to a rate.
  pxr::HdInterpolation interpolation = pxr::HdInterpolationConstant;
  // A scalar, vector or matrix, or an array of them; any other type is
  // dropped.
  pxr::VtValue value;
  // The index of the value of each element, or none when it is not indexed.
  pxr::VtIntArray indices;
  // The number of values that make up each element: several per point,
  // face or face-vertex. Only 1 is taken; larger ones are dropped.
  int element_size = 1;
};

// A mesh, as Hydra gives it: its topology, its points and its primvars, the
// normals among them when authored.
struct SourceMesh {
  // The path of its prim, for messages.
  std::string path;
  // Its faces, holes, orientation and subdivision scheme.
  pxr::HdMeshTopology topology;
  // Its creases, corners and interpolation rules, for subdivision.
  pxr::PxOsdSubdivTags subdiv_tags;
  // Its points at the frame, in the stage's units, in object space;
  // point3f[] when valid.
  pxr::VtValue points;
  // The motion samples of its points, each as long as `points`, when they
  // move within the shutter, converted to Imath's as Hydra gives them; none
  // otherwise.
  std::vector<std::vector<Imath::V3f>> point_motion;
  // Every primvar of every interpolation, `points` and `normals` included.
  std::vector<SourcePrimvar> primvars;
  // Whether it is seen from its back as well as its front.
  host::Sidedness sidedness = host::Sidedness::kSingleSided;
};

// Whether a mesh's topology asks for subdivision: any subdivisionScheme but
// none, and not empty. Such a mesh stands for its limit surface, and is
// converted by RefineMesh.
[[nodiscard]] bool IsSubdivided(const pxr::HdMeshTopology& topology);

// Where the normals of a mesh's host copy come from.
enum class NormalsSource : std::uint8_t {
  // They are its authored normals.
  kAuthored,
  // They are computed from its points: they change with them.
  kComputed,
};

// A mesh's host copy, and where its normals come from.
struct ConvertedMesh {
  // In meters, triangulated and wound counterclockwise.
  host::Mesh mesh;
  // kComputed tells the prim to recompute normals when only the points
  // change.
  NormalsSource normals = NormalsSource::kAuthored;
  // The longest edge of its triangles, in pixels, measured as the dicing
  // rate is, when it is subdivided; 0 otherwise.
  double longest_edge =
      0.0;  // How it was refined, when it is subdivided; zeros otherwise.
  subdivision::RefineStatistics refine{
      .faces = 0,
      .cage_triangles = 0,
      .min_edge_rate = 0,
      .max_edge_rate = 0,
      .rounds = 0,
  };
};

// Converts `source` into its host copy, with its lengths scaled by
// `meters_per_unit`: its polygons fanned into triangles, but for its holes,
// wound counterclockwise (leftHanded ones flipped); its points one array per
// motion sample; its numeric primvars at the rates devices take, the others
// dropped with a debug message. Authored normals are kept unless the mesh
// asks for subdivision; smooth ones are computed otherwise, from its points
// at the frame. Fails with the reason the mesh is invalid: points
// that are not point3f[], a face of fewer than three vertices, counts that
// do not add up to its indices, an index out of range, or a primvar whose
// size does not match its interpolation.
[[nodiscard]] std::expected<ConvertedMesh, std::string> ConvertMesh(
    const SourceMesh& source, double meters_per_unit);

// Converts `source`, a mesh that asks for subdivision, into its host copy,
// with its lengths scaled by `meters_per_unit`: its limit surface, refined
// through OpenSubdiv into triangles whose edges look shorter than the dicing
// rate of `view` on the closest of `instances`, with its creases, corners,
// holes and interpolation rules (subdivision::Refine). Its points are one
// array per motion sample; its normals, at each corner of a face's
// tessellation, are the limit surface's, at the frame; its vertex and
// varying primvars are refined as its points are, smoothly and linearly,
// its face-varying ones as faceVaryingLinearInterpolation says, and its
// uniform and constant ones kept, per source face and whole. Its authored
// normals are ignored, and its primvars of integers but uniform and
// constant ones dropped with a debug message. Fails as ConvertMesh does,
// and with the reason OpenSubdiv cannot refine it.
[[nodiscard]] std::expected<ConvertedMesh, std::string> RefineMesh(
    const SourceMesh& source, double meters_per_unit, const DicingView& view,
    std::span<const host::Instance> instances);

// The points of a mesh, with their lengths scaled by `meters_per_unit`, one
// array per motion sample: those of `motion`, each as long as `points`,
// when they move within the shutter, and `points`, at the frame, otherwise.
// Fails when `points` are not point3f[].
[[nodiscard]] std::expected<std::vector<host::HostBuffer<host::Float3>>,
                            std::string>
ConvertPoints(const pxr::VtValue& points,
              std::span<const std::vector<Imath::V3f>> motion,
              double meters_per_unit);

// How ReadPrimvars gives an indexed primvar. A mesh keeps the indices,
// which make face-varying seams; an instancer flattens them.
enum class PrimvarIndices : std::uint8_t {
  // Its values, and its indices.
  kKept,
  // Its values flattened through its indices, as Hydra's Get gives them.
  kFlattened,
};

// The primvars of the prim at `prim_id` of each of `interpolations`, in
// their order, indexed ones as `indices` says, at the frame. Their values
// are read as they are; nothing is checked here.
[[nodiscard]] std::vector<SourcePrimvar> ReadPrimvars(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    std::span<const pxr::HdInterpolation> interpolations,
    PrimvarIndices indices);

// The elements of the value of `source`, a primvar of the prim at `path`
// whose value is a numeric value or array, as a constant primvar holding
// them all, one after another; none, with a debug message, for a value of
// another type.
[[nodiscard]] std::optional<host::Primvar> ConstantPrimvar(
    const SourcePrimvar& source, std::string_view path);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_MESH_H_
