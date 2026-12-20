// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file refines a subdivision surface into triangles on its limit
// surface, through OpenSubdiv. It tessellates each face of the control cage,
// and cuts the edges until they look shorter than the dicing rate
// (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md). A mesh
// whose `subdivisionScheme` is not `none` comes here in its sync. Devices
// receive only the triangles.
//
// Subdivision surfaces. A mesh's points need not lie on the surface itself.
// They can be the control cage of a smooth surface, the limit surface. A
// subdivision scheme refines the cage step by step. Each step splits every
// face. It places every point, old and new, at a weighted average of its
// neighbors. The refined meshes converge to the limit surface. The weights
// make the limit smooth. Where the cage is regular, the limit is a known
// spline surface.
//
// Catmull-Clark, for any polygons. One step splits an n-sided face into n
// quads. P is an old point of valence n, where n edges meet. The new points
// are:
//
//   face point    f  = the average of the face's points
//   edge point    e  = (a + b + f₁ + f₂) / 4
//   vertex point  P′ = (F + 2 · R + (n − 3) · P) / n
//
// Here a and b are the edge's ends, and f₁, f₂ the face points on either
// side of it. F is the average of the n face points around P. R is the
// average of the midpoints of its n edges. For a regular point, n = 4 and
// P′ = (F + 2 · R + P) / 4.
//
// Where every face is a quad and every valence is 4, the limit is the
// uniform bicubic B-spline surface of the cage. That surface is C²: its
// second derivatives are continuous. An extraordinary point has a valence
// other than 4. There the limit is C¹, with continuous tangent planes.
//
// Loop, for triangles only. One step splits each triangle into four:
//
//   edge point    e  = 3/8 · (a + b) + 1/8 · (c + d)
//   vertex point  P′ = (1 − n · β) · P + β · Σ Qᵢ
//   β = (1/n) · (5/8 − (3/8 + 1/4 · cos(2π / n))²)
//
// Here a and b are the edge's ends, and c, d the opposite points of its two
// triangles. The Qᵢ are the n neighbors of P. Where every valence is 6, the
// limit is a quartic box spline, which is C². Elsewhere it is C¹.
//
// Bilinear splits faces as Catmull-Clark does, but places points by plain
// averages. Its limit is the cage's faces. A face is flat, or bilinear for
// a quad whose points are not coplanar.
//
// Sharpness. Every scheme's smooth rules round the cage off. Its boundary
// follows the boundary rule (BoundaryInterpolation). A crease is an edge of
// sharpness s ≥ 0. For its first ⌊s⌋ steps, the crease follows the sharp
// rules:
//
// - its edge point is its midpoint;
// - a point along it moves only along the crease, P′ = (a + 6 · P + b) / 8.
//
// After that it follows the smooth rules. The fractional part of s blends
// the two. An infinitely sharp crease stays sharp at every step. A corner is
// a point of sharpness s that stays put for its first s steps. The Creasing
// method says how s decreases from step to step.
//
// The limit surface, evaluated. umbra does not refine step by step to a
// fixed level. OpenSubdiv gives the limit surface of each face of the cage
// as a function of the face's parameters (u, v). Every point of it is a fixed
// weighted sum of nearby control points Cᵢ:
//
//   S(u, v) = Σᵢ wᵢ(u, v) · Cᵢ
//
// The weights wᵢ are the stencil. The derivatives of the weights give ∂S/∂u
// and ∂S/∂v. The unit normal is
//
//   N = (∂S/∂u × ∂S/∂v) / ‖∂S/∂u × ∂S/∂v‖
//
// umbra tessellates each face in (u, v). Each edge gets as many segments as
// its length on screen needs
// (include/umbra/render/frontend/subdivision/dicing.h). umbra evaluates the
// points of that tessellation on the limit surface.
//
// Primvars on the surface. Each interpolation rate follows its own rule:
//
// - A vertex primvar (UsdGeom's `vertex`) is subdivided exactly as the
//   points are, through the same stencil.
// - A varying primvar (`varying`) is interpolated linearly across each face.
// - A face-varying primvar (`faceVarying`) goes through a channel of its
//   own. Texture coordinates are face-varying in most meshes. The channel's
//   topology may be cut along seams. The face-varying interpolation rule
//   smooths the channel or keeps it linear.
//
// Primvar interpolation rates in general are explained in
// include/umbra/render/frontend/delegate/mesh.h.
//
// Sources:
// - Edwin Catmull and Jim Clark, "Recursively Generated B-spline Surfaces
//   on Arbitrary Topological Meshes", Computer-Aided Design 10(6), 1978,
//   doi:10.1016/0010-4485(78)90110-0. The face, edge and vertex rules above.
// - Charles Loop, "Smooth Subdivision Surfaces Based on Triangles", M.S.
//   thesis, University of Utah, 1987. The Loop rules and β above.
// - Tony DeRose, Michael Kass and Tien Truong, "Subdivision Surfaces in
//   Character Animation", Proceedings of SIGGRAPH 98, 1998,
//   doi:10.1145/280814.280826. Semi-sharp creases.
//
// OpenSubdiv implements all three. umbra calls its Far and Bfr layers.

#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::subdivision {

// The subdivision scheme of a surface: UsdGeomMesh's subdivisionScheme. The
// value `none` has no enumerator, since such a mesh is not subdivided.
enum class Scheme : std::uint8_t {
  // Faces split by plain averages. The limit surface is the cage's faces.
  kBilinear,
  // Catmull-Clark, for any polygons. A B-spline surface where regular.
  kCatmullClark,
  // Loop, for triangles only. A box spline surface where regular.
  kLoop,
};

// How the boundary of a surface is interpolated: UsdGeomMesh's
// interpolateBoundary.
enum class BoundaryInterpolation : std::uint8_t {
  // The faces along the boundary have no limit surface and are not
  // rendered. The cage's boundary only shapes its interior.
  kNone,
  // Boundary edges are infinitely sharp creases. The surface reaches the
  // cage's boundary as a B-spline curve of the boundary points.
  kEdgeOnly,
  // As kEdgeOnly. A boundary point with only two edges is also an
  // infinitely sharp corner, and the surface passes through it.
  kEdgeAndCorner,
};

// Where face-varying values are interpolated linearly: UsdGeomMesh's
// faceVaryingLinearInterpolation, as OpenSubdiv defines each value.
// Elsewhere the values are smoothed as the points are. A face-varying
// channel splits into islands along its seams, as texture coordinates split
// into UV charts. These rules say how much of an island's boundary stays
// pinned.
enum class FaceVaryingInterpolation : std::uint8_t {
  // Smooth everywhere. The islands' boundaries are smooth curves too.
  kNone,
  // Smooth, but the corners of every island stay where they are.
  kCornersOnly,
  // As kCornersOnly, and the points where three or more islands meet stay
  // too. USD's default.
  kCornersPlus1,
  // As kCornersPlus1, and the islands' concave corners and darts stay too.
  kCornersPlus2,
  // Linear along the whole boundary of every island, and smooth inside.
  kBoundaries,
  // Linear everywhere. Values are bilinear across each face, as on the cage.
  kAll,
};

// How the triangles of a Catmull-Clark surface are subdivided: UsdGeomMesh's
// triangleSubdivisionRule.
enum class TriangleSubdivision : std::uint8_t {
  // The Catmull-Clark rules, unchanged. They can leave the surface over a
  // triangle uneven.
  kCatmullClark,
  // OpenSubdiv's modified weights at triangles. They round the triangles
  // out more evenly.
  kSmooth,
};

// How sharpness decreases across the subdivision levels of a crease:
// UsdGeomMesh's creaseMethod, as OpenSubdiv takes it.
enum class Creasing : std::uint8_t {
  // Each step lowers every sharpness by 1.
  kUniform,
  // Each step averages a crease edge's sharpness with its neighbors' along
  // the crease. A crease of varying sharpness then fades smoothly.
  kChaikin,
};

// How the vertices of a face are ordered: UsdGeomMesh's orientation. It says
// which side of a face is its front.
enum class Orientation : std::uint8_t {
  // Counterclockwise seen from the front.
  kRightHanded,
  // Clockwise seen from the front. OpenSubdiv reverses the order.
  kLeftHanded,
};

// A sharp edge of a cage, between two of its points.
struct Crease {
  // The edge's ends, among the cage's points. Their order does not matter.
  contract::prim::PointIndex from;
  contract::prim::PointIndex to;
  // s, the steps for which the edge stays sharp. It may be fractional. 0 is
  // smooth, and 10 or more is infinitely sharp.
  float sharpness = 0.0F;
};

// A sharp point of a cage.
struct Corner {
  // The point, among the cage's points.
  contract::prim::PointIndex point;
  // s, as a crease's. 0 is smooth, and 10 or more is infinitely sharp. An
  // infinitely sharp corner lies on the surface.
  float sharpness = 0.0F;
};

// The control cage of a subdivision surface, in meters, in object space,
// and the rules it is refined by. The spans view the caller's arrays, which
// outlive Refine.
struct Cage {
  // Catmull-Clark by default, as UsdGeomMesh's.
  Scheme scheme = Scheme::kCatmullClark;
  // The rule for the cage's boundary edges and corners.
  BoundaryInterpolation boundary = BoundaryInterpolation::kEdgeAndCorner;
  // The rule for every face-varying channel.
  FaceVaryingInterpolation face_varying =
      FaceVaryingInterpolation::kCornersPlus1;
  // Catmull-Clark only: the rule for its triangles.
  TriangleSubdivision triangles = TriangleSubdivision::kCatmullClark;
  // How the sharpness of creases decreases step by step.
  Creasing creasing = Creasing::kUniform;
  // Which way round `face_vertex_indices` goes.
  Orientation orientation = Orientation::kRightHanded;
  // The number of points of each face, 3 or more.
  std::span<const std::uint32_t> face_vertex_counts;
  // The points of each face, in order, as indices into `points`.
  std::span<const std::uint32_t> face_vertex_indices;
  // The faces that are holes, as indices into `face_vertex_counts`. A hole
  // shapes the surface around it, but has no surface of its own.
  std::span<const std::uint32_t> holes;
  // The sharp edges, each once.
  std::span<const Crease> creases;
  // The sharp points, each once.
  std::span<const Corner> corners;
  // The cage's points at the frame. Edges are measured on screen from them,
  // and the normals are evaluated from them.
  std::span<const contract::prim::Float3> points;
  // The cage's points at each motion sample, each as many as `points`.
  // Empty when the points do not move within the shutter.
  std::span<const std::span<const contract::prim::Float3>> point_motion;
};

// How values given per point vary between the points.
// See include/umbra/render/frontend/delegate/mesh.h for the interpolation
// rates.
enum class Smoothness : std::uint8_t {
  // As the points vary: UsdGeom's vertex interpolation.
  kSmooth,
  // Linearly: UsdGeom's varying interpolation.
  kLinear,
};

// Values given per point of the cage, `components` numbers each, from 1 to
// 16.
struct PointValues {
  // components × the cage's point count numbers, point by point.
  std::span<const float> values;
  // From 1 (a float) to 16 (a 4 × 4 matrix).
  contract::prim::ComponentCount components{1};
  // Whether the values are subdivided as the points are, or linearly.
  Smoothness smoothness = Smoothness::kSmooth;
};

// Values given per face-vertex of the cage, `components` numbers each, from
// 1 to 16. The cage's face_varying rule interpolates them.
struct FaceVaryingValues {
  // The distinct values, `components` numbers each. Face-vertices share them
  // by index. Face-vertices on either side of a seam index different values,
  // and that makes the seam.
  std::span<const float> values;
  // From 1 to 16.
  contract::prim::ComponentCount components{1};
  // The value of each face-vertex, as an index into `values`.
  std::span<const std::uint32_t> indices;
};

// What a surface is diced for: the image of the active camera, the viewpoint
// of the surface's closest instance, and the dicing rate in pixels. See
// include/umbra/render/frontend/subdivision/dicing.h.
struct Dicing {
  // How a length in meters becomes pixels.
  ImageScale scale;
  // The instance transform and eye that edges are measured from.
  Viewpoint viewpoint;
  // The dicing rate r, positive.
  Pixels<double> rate{1.0};
};

// What Refine refines, and for what.
struct Surface {
  // The cage and its rules.
  Cage cage;
  // The primvars given per point, each refined into the Refinement's
  // point_values at the same index.
  std::span<const PointValues> point_values;
  // The face-varying primvars, one OpenSubdiv channel each, refined into
  // the Refinement's face_varying at the same index.
  std::span<const FaceVaryingValues> face_varying;
  // How finely to tessellate.
  Dicing dicing;
};

// Is the tag of the tessellations a refinement takes. The first counts, and
// so does each round that cuts edges finer.
struct Round {
  using Rep = std::uint32_t;
};

// How many tessellations a refinement took.
using RoundCount = base::quantity::Count<Round>;

// What a refinement took: the cage's size, and how finely it was cut.
struct RefineStatistics {
  // The faces of the cage, holes included.
  contract::prim::FaceCount faces;
  // The cage's triangles. Each face but the holes fans into n − 2. The
  // frame's statistics sum it
  // (include/umbra/contract/metric/frame_statistics.h).
  contract::metric::TriangleCount cage_triangles;
  // The least and the most segments any edge of the cage is cut into, from 1
  // to kMaxEdgeRate.
  SegmentCount min_edge_rate{1};
  SegmentCount max_edge_rate{1};
  // The tessellations it took, from 1 to the most Refine allows.
  RoundCount rounds;
};

// A surface refined into triangles on its limit surface, wound
// counterclockwise.
//
// The faces of the cage that meet at a point share it, so the refinement is
// watertight. Each face's tessellation also has corners of its own. The
// values that may differ on either side of an edge are given at the
// corners: the normals across a crease, and the face-varying values.
struct Refinement {
  // The positions of the points, one array per motion sample. Without
  // motion, the frame's array alone.
  std::vector<std::vector<contract::prim::Float3>> points;
  // Indices into each array of `points`, counterclockwise.
  std::vector<contract::prim::Triangle> triangles;
  // The face of the cage each triangle comes from: its source face.
  std::vector<std::uint32_t> source_faces;
  // Three per triangle, in the triangle's order: the corner of each point.
  // A corner is an index into the values per corner.
  std::vector<std::uint32_t> corners;
  // The unit normal of the limit surface at each corner, three numbers each,
  // in object space, at the frame. The normals do not move with the points.
  std::vector<float> normals;
  // The values of each PointValues, at each point.
  std::vector<std::vector<float>> point_values;
  // The values of each FaceVaryingValues, at each corner.
  std::vector<std::vector<float>> face_varying;
  // The longest edge of a triangle on screen. It is measured as the dicing
  // rate is: on the closest instance, at the frame.
  Pixels<double> longest_edge{0.0};
  // How the surface was refined.
  RefineStatistics statistics;
};

// Refines `surface` into triangles on its limit surface:
// 1. It tessellates each face of the cage. Holes and faces with no limit
//    surface are left out.
// 2. It cuts each edge into the segments EdgeRate gives for the edge's
//    length in pixels, along the limit surface.
// 3. Where any edge of a face's triangles is longer than the dicing rate, it
//    cuts the face's edges further. It stops when none is longer, or when
//    kMaxEdgeRate or the most rounds stop it.
//
// The faces are refined in parallel. The refinement is the same, bit for
// bit, on any number of threads. Refine fails with the reason when
// OpenSubdiv cannot refine the cage: a Loop cage with a face of more than
// three points, or a topology OpenSubdiv rejects.
[[nodiscard]] std::expected<Refinement, std::string> Refine(
    const Surface& surface);

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
