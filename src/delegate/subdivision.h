// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The refinement of a subdivision surface into triangles on its limit
// surface, through OpenSubdiv: each face of its control cage is tessellated,
// its edges cut until they look shorter than the dicing rate
// (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md). A mesh
// whose `subdivisionScheme` is not `none` comes here in its sync; devices
// receive only the triangles.
//
// Subdivision surfaces. A mesh's points need not be the surface itself: they
// can be the control cage of a smooth surface, its limit surface. A
// subdivision scheme refines the cage step by step, each step splitting
// every face and placing every point, old and new, at a weighted average of
// its neighbours; the refined meshes converge to the limit surface. The
// weights are chosen so that the limit is smooth, and so that, where the
// cage is regular, it is a known spline surface.
//
// Catmull-Clark, for any polygons. One step splits an n-sided face into n
// quads. With P an old point of valence n (n edges meet there):
//
//   face point   f = the average of the face's points;
//   edge point   e = (a + b + f₁ + f₂) / 4, a and b the edge's ends and
//                    f₁, f₂ the face points on either side;
//   vertex point P' = (F + 2 R + (n − 3) P) / n, F the average of the n
//                    face points around P and R that of the midpoints of
//                    its n edges.
//
// Where every face is a quad and every valence 4, the limit is the uniform
// bicubic B-spline surface of the cage, C² (continuous to its second
// derivatives); at an extraordinary point, of valence other than 4, it is
// C¹, with continuous tangent planes.
//
// Loop, for triangles only. One step splits each triangle into four. An
// edge point is 3/8 (a + b) + 1/8 (c + d), a and b the edge's ends and c, d
// the opposite points of its two triangles; a vertex point is
// (1 − n β) P + β Σ Qᵢ over its n neighbours Qᵢ, with
// β = (1/n) (5/8 − (3/8 + 1/4 cos(2π / n))²). Where every valence is 6 the
// limit is a quartic box spline, C²; elsewhere C¹.
//
// Bilinear splits faces as Catmull-Clark does but places points by plain
// averages: its limit is the cage's faces, flat, or bilinear for a quad
// whose points are not coplanar.
//
// Sharpness. Every scheme's smooth rules round the cage off. Its boundary
// follows the boundary rule (BoundaryInterpolation). A crease is an edge of
// sharpness s ≥ 0: for its first ⌊s⌋ steps it is refined with the sharp
// rules (its edge point is its midpoint, and a point along it moves only
// along the crease, P' = (a + 6 P + b) / 8), then with the smooth ones, the
// fractional part blending the two; an infinitely sharp crease stays sharp
// at every step. A corner is a point of sharpness s that stays put for its
// first s steps. How s decreases from step to step is the Creasing method.
//
// The limit surface, evaluated. umbra does not refine step by step to a
// fixed level. OpenSubdiv gives, per face of the cage, its limit surface as
// a function of the face's parameters (u, v): every point of it is a fixed
// weighted sum of nearby control points, S(u, v) = Σᵢ wᵢ(u, v) Cᵢ, the
// weights wᵢ being the stencil, with ∂S/∂u and ∂S/∂v from the derivatives
// of the weights. The unit normal is N = (∂S/∂u × ∂S/∂v) / ‖∂S/∂u × ∂S/∂v‖.
// umbra tessellates each face in (u, v), at as many segments per edge as
// its length on screen needs (src/delegate/dicing.h), and evaluates the
// points of that tessellation on the limit surface.
//
// Primvars on the surface. A vertex primvar (UsdGeom's `vertex`) is
// subdivided exactly as the points are, through the same stencil; a
// varying one (`varying`) is interpolated linearly across each face; a
// face-varying one (`faceVarying`, texture coordinates in most meshes)
// through a channel of its own whose topology may be cut along seams, and
// that the face-varying interpolation rule smooths or keeps linear. Primvar
// interpolation rates in general: see src/delegate/mesh.h.
//
// Sources:
// - Edwin Catmull and Jim Clark, "Recursively Generated B-spline Surfaces
//   on Arbitrary Topological Meshes", Computer-Aided Design 10(6), 1978,
//   doi:10.1016/0010-4485(78)90110-0; the face, edge and vertex rules
//   above.
// - Charles Loop, "Smooth Subdivision Surfaces Based on Triangles", M.S.
//   thesis, University of Utah, 1987; the Loop rules and β above.
// - Tony DeRose, Michael Kass and Tien Truong, "Subdivision Surfaces in
//   Character Animation", Proceedings of SIGGRAPH 98, 1998,
//   doi:10.1145/280814.280826; semi-sharp creases.
// OpenSubdiv implements all three; umbra calls its Far and Bfr layers.

#ifndef UMBRA_DELEGATE_SUBDIVISION_H_
#define UMBRA_DELEGATE_SUBDIVISION_H_

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "dicing.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal::subdivision {

// The subdivision scheme of a surface: UsdGeomMesh's subdivisionScheme,
// but for `none`, which is not subdivided.
enum class Scheme : std::uint8_t {
  // Faces split by plain averages: the limit surface is the cage's faces.
  kBilinear,
  // Catmull-Clark, for any polygons: a B-spline surface where regular.
  kCatmullClark,
  // Loop: every face a triangle; a box spline surface where regular.
  kLoop,
};

// How the boundary of a surface is interpolated: UsdGeomMesh's
// interpolateBoundary.
enum class BoundaryInterpolation : std::uint8_t {
  // The faces along the boundary have no limit surface and are not
  // rendered; the cage's boundary only shapes its interior.
  kNone,
  // Boundary edges are infinitely sharp creases: the surface reaches the
  // cage's boundary as a B-spline curve of its boundary points.
  kEdgeOnly,
  // As kEdgeOnly, and a boundary point with only two edges is also an
  // infinitely sharp corner, which the surface passes through.
  kEdgeAndCorner,
};

// Where face-varying values are interpolated linearly: UsdGeomMesh's
// faceVaryingLinearInterpolation, as OpenSubdiv defines each. Elsewhere they
// are smoothed as the points are. A face-varying channel splits into
// islands along its seams (texture coordinates cut into UV charts); these
// rules say how much of an island's boundary stays pinned.
enum class FaceVaryingInterpolation : std::uint8_t {
  // Smooth everywhere: the islands' boundaries too, as smooth curves.
  kNone,
  // Smooth, but the corners of every island stay where they are.
  kCornersOnly,
  // As kCornersOnly, and the points where three or more islands meet;
  // USD's default.
  kCornersPlus1,
  // As kCornersPlus1, and the islands' concave corners and darts.
  kCornersPlus2,
  // Linear along the whole boundary of every island, smooth inside.
  kBoundaries,
  // Linear everywhere: bilinear across each face, as on the cage.
  kAll,
};

// How the triangles of a Catmull-Clark surface are subdivided: UsdGeomMesh's
// triangleSubdivisionRule.
enum class TriangleSubdivision : std::uint8_t {
  // The Catmull-Clark rules unchanged, which can leave the surface over a
  // triangle uneven.
  kCatmullClark,
  // OpenSubdiv's modified weights at triangles, which round them out more
  // evenly.
  kSmooth,
};

// How sharpness decreases across the subdivision levels of a crease:
// UsdGeomMesh's creaseMethod, as OpenSubdiv takes it.
enum class Creasing : std::uint8_t {
  // Each step lowers every sharpness by 1.
  kUniform,
  // Each step averages a crease edge's sharpness with its neighbours' along
  // the crease, so that a crease of varying sharpness fades smoothly.
  kChaikin,
};

// How the vertices of a face are ordered: UsdGeomMesh's orientation, which
// says which side of a face its front is.
enum class Orientation : std::uint8_t {
  // Counterclockwise seen from the front.
  kRightHanded,
  // Clockwise seen from the front; OpenSubdiv reverses it.
  kLeftHanded,
};

// A sharp edge of a cage, between two of its points.
struct Crease {
  // The edge's ends, as indices into the cage's points; their order does
  // not matter.
  std::uint32_t from = 0;
  std::uint32_t to = 0;
  // s: the steps for which the edge stays sharp, fractional allowed; 0 is
  // smooth, and 10 or more is infinitely sharp.
  float sharpness = 0.0F;
};

// A sharp point of a cage.
struct Corner {
  // An index into the cage's points.
  std::uint32_t point = 0;
  // s, as a crease's: 0 smooth, 10 or more infinitely sharp, the surface
  // then passing through the point.
  float sharpness = 0.0F;
};

// The control cage of a subdivision surface, in meters, in object space,
// and the rules it is refined by. The spans view the caller's arrays,
// which outlive Refine.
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
  // The points of each face, in order: indices into `points`.
  std::span<const std::uint32_t> face_vertex_indices;
  // The faces that are holes, as indices into `face_vertex_counts`: they
  // shape the surface around them but have none of their own.
  std::span<const std::uint32_t> holes;
  // The sharp edges, each once.
  std::span<const Crease> creases;
  // The sharp points, each once.
  std::span<const Corner> corners;
  // Its points at the frame: the cage that is measured on screen and that
  // the normals are evaluated from.
  std::span<const device::Float3> points;
  // Its points at each motion sample, each as many as `points`; none when
  // they do not move within the shutter.
  std::span<const std::span<const device::Float3>> point_motion;
};

// How values given per point vary between the points.
// See src/delegate/mesh.h for the interpolation rates.
enum class Smoothness : std::uint8_t {
  // As the points do: UsdGeom's vertex interpolation.
  kSmooth,
  // Linearly: UsdGeom's varying interpolation.
  kLinear,
};

// Values given per point of the cage, `components` numbers each, 1 to 16.
struct PointValues {
  // components × the cage's point count numbers, point by point.
  std::span<const float> values;
  // From 1 (a float) to 16 (a 4x4 matrix).
  std::uint32_t components = 1;
  // Whether they are subdivided as the points or linearly.
  Smoothness smoothness = Smoothness::kSmooth;
};

// Values given per face-vertex of the cage, `components` numbers each, 1 to
// 16, interpolated as the cage's face_varying says.
struct FaceVaryingValues {
  // The distinct values, `components` numbers each, which face-vertices
  // share by index: face-vertices on either side of a seam index different
  // values, which makes the seam.
  std::span<const float> values;
  // From 1 to 16.
  std::uint32_t components = 1;
  // The value of each face-vertex: an index into `values`.
  std::span<const std::uint32_t> indices;
};

// What a surface is diced for: the image of the active camera, the
// viewpoint of its closest instance, and the dicing rate, in pixels.
// See src/delegate/dicing.h.
struct Dicing {
  // How a length in meters becomes pixels.
  ImageScale scale;
  // The instance transform and eye that edges are measured from.
  Viewpoint viewpoint;
  // The dicing rate r, in pixels, positive.
  double rate = 1.0;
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

// What a refinement took: its cage's size and how finely it was cut.
struct RefineStatistics {
  // The faces of the cage, holes included.
  std::uint32_t faces = 0;
  // The cage's triangles, each face but its holes fanned into n − 2.
  std::uint64_t cage_triangles = 0;
  // The least and the most segments any edge of the cage was cut into,
  // 1 to kMaxEdgeRate.
  std::uint32_t min_edge_rate = 1;
  std::uint32_t max_edge_rate = 1;
  // The tessellations it took, 1 to the most Refine allows: the first, and
  // one for each round that cut edges finer.
  std::uint32_t rounds = 0;
};

// A surface refined into triangles on its limit surface, wound
// counterclockwise.
//
// Its points are shared by the faces of the cage that meet there, so that
// it is watertight. Each face's tessellation also has corners of its own,
// which the values that may differ on either side of an edge are given at:
// its normals, across a crease, and its face-varying values.
struct Refinement {
  // The positions of its points, one array per motion sample: the frame's
  // alone without motion.
  std::vector<std::vector<device::Float3>> points;
  // Indices into each array of `points`, counterclockwise.
  std::vector<device::Triangle> triangles;
  // The face of the cage each triangle comes from: its source face.
  std::vector<std::uint32_t> source_faces;
  // Three per triangle, in the triangle's order: the corner of each point,
  // an index into the values per corner.
  std::vector<std::uint32_t> corners;
  // The unit normal of the limit surface at each corner, three numbers
  // each, in object space, at the frame: it does not move with the points.
  std::vector<float> normals;
  // The values of each PointValues, at each point.
  std::vector<std::vector<float>> point_values;
  // The values of each FaceVaryingValues, at each corner.
  std::vector<std::vector<float>> face_varying;
  // The longest edge of a triangle, in pixels, measured as the dicing rate
  // is: on the closest instance, at the frame.
  double longest_edge = 0.0;  // How it was refined.
  RefineStatistics statistics;
};

// Refines `surface` into triangles: each face of its cage tessellated, but
// for its holes and the faces with no limit surface, each of its edges cut
// into the segments EdgeRate gives for its length in pixels along the limit
// surface, and cut further, for a face where any edge of a triangle is
// longer than the dicing rate, until none is or kMaxEdgeRate stops it.
// Its faces are refined in parallel, and the refinement is the same, bit for
// bit, on any number of threads. Fails with the reason when OpenSubdiv
// cannot refine the cage: a Loop cage with a face of more than three
// points, or a topology it rejects.
[[nodiscard]] std::expected<Refinement, std::string> Refine(
    const Surface& surface);

}  // namespace umbra::delegate::internal::subdivision

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_SUBDIVISION_H_
