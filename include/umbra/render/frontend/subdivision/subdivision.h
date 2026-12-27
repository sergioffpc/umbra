// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Subdivision surfaces: smooth surfaces that a mesh describes with few points.
// This file owns what a cage, a limit surface, a subdivision scheme, a crease
// and a limit stencil are. It declares Refine, which covers a limit surface
// with triangles, through the OpenSubdiv library.
//
// The problem. A mesh is a list of points, and a list of flat faces that join
// them (include/umbra/render/frontend/delegate/mesh.h). A smooth shape, such as
// a cheek, needs a great many small faces to look round. An artist cannot move
// so many points by hand.
//
// The solution. The artist moves a few points, and a fixed rule makes a smooth
// surface from them. The few points and their faces are the control cage. The
// rule works in steps. Each step splits every face into smaller ones, and
// places every point at an average of the points around it. An average pulls in
// what sticks out, so the shape gets rounder. Here is the cage of a long square
// tube, seen from its end:
//
//          cage               one step              limit
//   ●───────────────●          ─ ● ─               ╭─────╮
//   │               │      ● ─       ─ ●        ╭──╯     ╰──╮
//   │               │     ╱             ╲      ╭╯           ╰╮
//   │               │    ●               ●     │             │
//   │               │     ╲             ╱      ╰╮           ╭╯
//   │               │      ● ─       ─ ●        ╰──╮     ╭──╯
//   ●───────────────●          ─ ● ─               ╰─────╯
//
// The step keeps the middle of each side in place, and pulls the corners in.
//
// Each step changes the shape less than the one before. So the shapes close in
// on one smooth surface, the limit surface. That is what umbra renders, and the
// cage itself is never seen. A USD mesh asks for it with its attribute
// `subdivisionScheme`. The value names the rule, the subdivision scheme. The
// value `none` keeps the mesh as it is.
//
// Catmull-Clark takes faces of any number of sides. One step cuts a face of n
// sides into n quads, faces of four sides. It makes three kinds of points:
//
//   P′────e────P′    f   a face point, one per face: the average of the
//   │     │     │        face's points
//   e─────f─────e    e   an edge point, one per edge: the average of the
//   │     │     │        edge's two ends and of the face points beside it
//   P′────e────P′    P′  a vertex point: an old point P, pulled toward the
//                        faces and edges around it
//
// For example, take a cube whose corners have coordinates 1 and −1. The face
// point of its top is (0, 0, 1), in the middle. The edge point of an upright
// edge is (¾, ¾, 0), a little inside. The corner (1, 1, 1) goes to
// (5/9, 5/9, 5/9), far inside. The cube is on its way to a ball-like shape.
//
// The number n of edges that meet at a point is its valence. With a and b the
// ends of an edge, and f₁ and f₂ the face points beside it, the rules are:
//
//   e  = (a + b + f₁ + f₂) / 4
//   P′ = (F + 2·R + (n − 3)·P) / n
//
// F is the average of the face points around P, and R that of the midpoints of
// the edges around P. The sums run over each coordinate apart.
//
// How smooth the limit is. Where all faces are quads and four edges meet at
// each point, the cage is regular. The limit is there a known surface, the
// uniform bicubic B-spline. Neither its direction nor its bending jumps
// anywhere, which is called C². A point of another valence is an extraordinary
// point. At its place on the limit, the direction still does not jump, but the
// bending may, which is called C¹. The surface has no visible edge there.
//
// Loop takes triangles only. One step cuts each into four:
//
//           P′
//          ╱  ╲          e = 3/8·(a + b) + 1/8·(c + d)
//         e────e
//        ╱ ╲  ╱ ╲        P′ = (1 − n·β)·P + β·(Q₁ + … + Qₙ)
//      P′───e────P′      β  = (1/n)·(5/8 − (3/8 + 1/4·cos(2π / n))²)
//
// Again a and b are the ends of an edge. c and d are the far points of the two
// triangles beside it. The Qᵢ are the n points that an edge joins to P. Here a
// point is regular when n = 6. The limit is then a quartic box spline, which is
// C². At an extraordinary point it is C¹.
//
// Bilinear splits faces as Catmull-Clark does, but rounds nothing. An edge
// point is the middle of its edge, and an old point stays where it is. So the
// limit has the shape of the cage. A quad whose four points do not lie in one
// plane becomes a smoothly twisted patch.
//
// Creases. A scheme rounds everything, and a table has edges that must not be
// round. A crease is an edge of the cage that resists. Its sharpness s says for
// how many steps:
//
// - In each of the first steps, the edge follows the sharp rules. Its edge
//   point is its midpoint. A point P where two sharp edges meet, with a and b
//   their other ends, goes to P′ = (a + 6·P + b) / 8. So the crease is rounded
//   only along itself, and nothing beside it pulls it in.
// - Each step lowers s by 1. Once s is 0, the edge follows the smooth rules.
// - A step that starts with s between 0 and 1 blends the two. At s = 0.5, it
//   takes half of each.
//
//     s = 0          s = 2          s ≥ 10
//     ╭─────         ╭─────         ┌─────
//    ╱               │              │
//   │                │              │
//
// A crease of sharpness 2 looks like an edge with a small rounding. From 10 up,
// the edge stays sharp at every step. A corner is a point with a sharpness of
// its own: it stays put while it is sharp. So does a point where three or more
// sharp edges meet. Creasing says how s falls from step to step.
//
// The boundary. An edge with a face on one side only has no second face point.
// BoundaryInterpolation says what happens there.
//
// From steps to a formula. umbra never takes the steps. OpenSubdiv finds a
// point of the limit surface directly. A point of a face is named by two
// numbers, (u, v). On a quad, u goes from 0 to 1 along one side, and v along
// the next. Every step only averages points, so any point of the limit is in
// the end one weighted average of cage points nearby, the control points of the
// face. The list of their weights is the limit stencil. For a regular
// Catmull-Clark point, the stencil covers the point and its eight neighbors:
//
//   1    4    1
//   4   16    4      each divided by 36, so that they add up to 1
//   1    4    1
//
// A weight depends on (u, v) and on how the faces join, and not on where the
// points are. So one stencil serves the points at every time, and their
// primvars too. With wᵢ the weights and Cᵢ the control points, the point is
//
//   S(u, v) = w₁·C₁ + w₂·C₂ + … = Σ wᵢ(u, v)·Cᵢ
//
// Near an extraordinary point or a crease, OpenSubdiv takes a number of steps
// itself, and approximates the limit from there.
//
// The normal. Let u grow a little. The point S then moves along the surface.
// That move, for each unit of u, is a vector called ∂S/∂u, and a tangent. A
// second list of weights gives it, and a third gives ∂S/∂v. The normal is at a
// right angle to both, so it is their cross product, brought to length 1
// (include/umbra/base/math/values.h):
//
//   N = (∂S/∂u × ∂S/∂v) / |∂S/∂u × ∂S/∂v|
//
// Cutting it. umbra cuts each face in (u, v), and finds the point of the limit
// at each cut. How many cuts an edge gets depends on how long it looks
// (include/umbra/render/frontend/subdivision/dicing.h and
// docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md). The devices
// receive only the triangles.
//
// Primvars. A primvar is a named value on the surface, such as a color
// (include/umbra/render/frontend/delegate/mesh.h). It follows one of three
// rules:
//
// - A `vertex` primvar has a value per point, and varies as the points do,
//   through the same stencil.
// - A `varying` primvar has a value per point too, but varies linearly over
//   each face.
// - A `faceVarying` primvar has a value per corner of each face. Two faces may
//   thus give two values at the point they share. Texture coordinates need
//   this. They lay the surface flat on a picture, and have to cut it open
//   somewhere, along a seam. The values form a cage of their own, a channel,
//   which is cut at the seams. FaceVaryingInterpolation says how it is
//   smoothed.
//
// Sources:
// - Edwin Catmull and Jim Clark, "Recursively Generated B-spline Surfaces
//   on Arbitrary Topological Meshes", Computer-Aided Design 10(6), 1978,
//   doi:10.1016/0010-4485(78)90110-0; the face, edge and vertex rules.
// - Charles Loop, "Smooth Subdivision Surfaces Based on Triangles", M.S.
//   thesis, University of Utah, 1987; the Loop rules and β.
// - Tony DeRose, Michael Kass and Tien Truong, "Subdivision Surfaces in
//   Character Animation", Proceedings of SIGGRAPH 98, 1998,
//   doi:10.1145/280814.280826; semi-sharp creases.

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
  // No rule. The faces along the boundary then lack the neighbors that a
  // limit surface needs. They have none, and are not rendered. They only
  // shape the faces inside.
  kNone,
  // Boundary edges are infinitely sharp creases. The surface ends in a
  // smooth curve, a B-spline that only the boundary points shape.
  kEdgeOnly,
  // As kEdgeOnly. A boundary point with only two edges is also an
  // infinitely sharp corner, and the surface passes through it.
  kEdgeAndCorner,
};

// Where face-varying values are interpolated linearly: UsdGeomMesh's
// faceVaryingLinearInterpolation, as OpenSubdiv defines each value.
// Elsewhere the values are smoothed as the points are.
//
// The seams cut a face-varying channel into islands. For texture
// coordinates, an island is one piece of the surface laid flat on the
// picture. Smoothing rounds the outline of an island too, so the picture
// slides near the seams. These rules say which parts of an outline stay
// where they are. They go from the smoothest to the most linear.
enum class FaceVaryingInterpolation : std::uint8_t {
  // Smooth everywhere. The islands' boundaries are smooth curves too.
  kNone,
  // Smooth, but the corners of every island stay where they are.
  kCornersOnly,
  // As kCornersOnly, and the points where three or more islands meet stay
  // too. USD's default.
  kCornersPlus1,
  // As kCornersPlus1, and two more kinds of points stay too: the corners
  // where an outline turns inward, and the darts, where a seam ends inside
  // an island.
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

// How the sharpness of a crease decreases from step to step: UsdGeomMesh's
// creaseMethod, as OpenSubdiv takes it. Infinite sharpness never decreases.
enum class Creasing : std::uint8_t {
  // Each step lowers every sharpness by 1.
  kUniform,
  // Each step first averages an edge's sharpness with that of its neighbors
  // along the crease, and then lowers it by 1. A crease whose edges differ
  // in sharpness then fades smoothly from one to the next.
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
  // s, the number of steps for which the edge stays sharp. It may have a
  // fraction. 0 is smooth, and 10 or more is infinitely sharp.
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
// of the instance that looks largest, and the dicing rate in pixels. See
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
// The faces of the cage that meet at a point share it, so no crack opens
// between them (src/render/frontend/subdivision/subdivision_tessellation.cc).
// Values that may differ on either side of an edge are not given at the
// points, but at the corners, which belong to one face each. These are the
// normals, which differ across a crease, and the face-varying values.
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
  // Prototype: (u, v) of each corner in its face.
  std::vector<float> face_uv;
  // The values of each PointValues, at each point.
  std::vector<std::vector<float>> point_values;
  // The values of each FaceVaryingValues, at each corner.
  std::vector<std::vector<float>> face_varying;
  // The longest edge of a triangle on screen. It is measured as the dicing
  // rate is: on the instance that looks largest, at the frame.
  Pixels<double> longest_edge{0.0};
  // How the surface was refined.
  RefineStatistics statistics;
};

// Refines `surface` into triangles on its limit surface:
// 1. It tessellates each face of the cage. Holes and faces with no limit
//    surface are left out.
// 2. It measures each edge of the cage in pixels, along the limit surface,
//    and cuts it into segments short enough for the triangles between them to
//    stay within the dicing rate.
// 3. Where any edge of a face's triangles is longer than the dicing rate, it
//    cuts the face's edges further. It stops when none is longer, or when
//    kMaxEdgeRate or the most rounds stop it.
//
// The faces are refined in parallel. The refinement is the same, bit for
// bit, on any number of threads. Refine fails with the reason when
// OpenSubdiv cannot refine the cage: a Loop cage with a face that is not a
// triangle, a cage too large for OpenSubdiv's indices, or a topology that
// OpenSubdiv rejects.
[[nodiscard]] std::expected<Refinement, std::string> Refine(
    const Surface& surface);

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
