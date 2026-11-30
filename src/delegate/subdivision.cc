// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a cage is refined into triangles on its limit surface with
// OpenSubdiv's Far and Bfr layers. Subdivision surfaces, their rules and the
// limit surface: see src/delegate/subdivision.h; the dicing measure: see
// src/delegate/dicing.h.
//
// 1. CreateRefiner describes the cage to Far (faces, holes, creases,
//    corners, one face-varying channel per face-varying primvar) with the
//    scheme and options, and Far builds the base level of its topology.
// 2. RateEdges gives every edge of the cage a rate, its count of segments:
//    for each face with a limit surface, it walks each edge along the limit
//    surface in kEdgeSamples steps, sums the steps' lengths in pixels from
//    the closest viewpoint, and takes ⌈pixels / target⌉. An edge shared by
//    two faces keeps the larger of their rates, so both cut it alike. The
//    faces are measured in parallel, each into rates of its own, and the
//    larger of each edge's is taken after.
// 3. Tessellate cuts each face into triangles in its (u, v) parameters at
//    those rates (Bfr::Tessellation), its inner rates as fine as its
//    finest edges, in three passes:
//    a. in parallel, each face's pattern, of which it keeps the counts:
//       its coordinates, its triangles and the inner coordinates of each
//       of its edges;
//    b. serially, face by face in index order, a cheap walk that gives out
//       the points' indices. A point at a vertex or along an edge of the
//       cage is made once, by the first face that reaches it, and reused,
//       walked in reverse when needed, by every other face: the surface is
//       watertight. A face's interior points are its own. The walk also
//       places each face's corners and triangles after the previous
//       face's, as running sums of their counts;
//    c. in parallel, each face builds its pattern again and evaluates its
//       points and corners, as step 4 says, and writes its triangles, each
//       into the place the walk gave it, which no other face writes.
//    The walk in face order is what makes the result the same, bit for
//    bit, on any number of threads, run to run: which face owns a shared
//    point, and so every index and which face's surface a shared point is
//    evaluated on, depends on the faces' order alone, never on which
//    thread got there first.
// 4. Each new point is evaluated on the limit surface through its stencil,
//    by the face that made it, at the frame and at every motion sample, and
//    so are the primvars given per point. Each corner of each face (every
//    tessellation coordinate of the face, shared point or not) gets its own
//    normal and face-varying values, so that they may differ across a
//    crease or a seam.
// 5. Once every point is placed, each triangle's edges are measured in
//    pixels, face by face in parallel. CutFurther raises the rates of the
//    edges of any face whose longest triangle edge L exceeds the dicing
//    rate r, scaling each by L / r, and Tessellate runs again, for at most
//    kMaxRounds tessellations in all.
//
// The parallel passes run on oneTBB's threads
// (docs/adr/0001-onetbb-thread-pool.md), nested in Hydra's parallel sync of
// the meshes, so that one large mesh takes every thread as many small ones
// do.
//
// The tessellation, not a refinement level, is what adapts to the screen:
// OpenSubdiv evaluates the limit surface at any (u, v), so each edge gets
// exactly the segments its size needs and faces of different rates still
// meet edge to edge.

#include "subdivision.h"

#include <Imath/ImathVec.h>
#include <oneapi/tbb/enumerable_thread_specific.h>
#include <oneapi/tbb/parallel_for.h>
#include <opensubdiv/bfr/parameterization.h>
#include <opensubdiv/bfr/refinerSurfaceFactory.h>
#include <opensubdiv/bfr/surface.h>
#include <opensubdiv/bfr/tessellation.h>
#include <opensubdiv/far/topologyDescriptor.h>
#include <opensubdiv/far/topologyLevel.h>
#include <opensubdiv/far/topologyRefiner.h>
#include <opensubdiv/far/topologyRefinerFactory.h>
#include <opensubdiv/far/types.h>
#include <opensubdiv/sdc/options.h>
#include <opensubdiv/sdc/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <numbers>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dicing.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"
#include "umbra/device/transforms.h"

namespace umbra::delegate::internal::subdivision {
namespace {

// OpenSubdiv's layers: Bfr evaluates and tessellates one face's limit
// surface, Far holds the cage's topology, Sdc names the schemes and rules.
namespace bfr = ::OpenSubdiv::Bfr;
namespace far = ::OpenSubdiv::Far;
namespace sdc = ::OpenSubdiv::Sdc;

using far::ConstIndexArray;
using far::Index;
// The limit surface of one face of the cage, in float: its parameterization
// and how to evaluate it from its control points.
using FaceSurface = bfr::Surface<float>;
// What builds a FaceSurface for any face of a Far topology, for vertex,
// varying or face-varying data. Not thread-safe: it caches the irregular
// patches it builds, by their topology, without a lock.
using SurfaceFactory = bfr::RefinerSurfaceFactory<>;
// A point (u, v) in a face's parameter domain: the unit square for a quad,
// the unit triangle for a triangle, and sub-squares for an n-sided face.
using Uv = std::array<float, 2>;

// Element `index` of `values`, checked against its bounds.
template <typename T>
const T& ElementOf(std::span<const T> values, std::size_t index) {
  return values.subspan(index, 1).front();
}
// A value of a primvar: at most 16 numbers, those of a 4x4 matrix.
using Value = std::array<float, 16>;

// The segments an edge's length on screen is measured along: the limit
// curve over a cage edge bends, and its chord would underestimate it, so it
// is summed as a polyline of this many straight steps.
constexpr int kEdgeSamples = 4;

// The most tessellations of a surface: the first, and those that cut the
// faces whose triangles are still too long. Each round re-evaluates the
// whole surface, so they are few; a face still too long after them is
// left as it is.
constexpr int kMaxRounds = 4;

// No point: a vertex or an edge of the cage whose points no face has made
// yet.
constexpr std::uint32_t kNoPoint = std::numeric_limits<std::uint32_t>::max();

// OpenSubdiv's scheme for `scheme`.
sdc::SchemeType SchemeOf(Scheme scheme) {
  switch (scheme) {
    case Scheme::kBilinear:
      return sdc::SCHEME_BILINEAR;
    case Scheme::kLoop:
      return sdc::SCHEME_LOOP;
    case Scheme::kCatmullClark:
      break;
  }
  return sdc::SCHEME_CATMARK;
}

// OpenSubdiv's boundary rule for `boundary`.
sdc::Options::VtxBoundaryInterpolation BoundaryOf(
    BoundaryInterpolation boundary) {
  switch (boundary) {
    case BoundaryInterpolation::kNone:
      return sdc::Options::VTX_BOUNDARY_NONE;
    case BoundaryInterpolation::kEdgeOnly:
      return sdc::Options::VTX_BOUNDARY_EDGE_ONLY;
    case BoundaryInterpolation::kEdgeAndCorner:
      break;
  }
  return sdc::Options::VTX_BOUNDARY_EDGE_AND_CORNER;
}

// OpenSubdiv's face-varying rule for `interpolation`.
sdc::Options::FVarLinearInterpolation FaceVaryingOf(
    FaceVaryingInterpolation interpolation) {
  switch (interpolation) {
    case FaceVaryingInterpolation::kNone:
      return sdc::Options::FVAR_LINEAR_NONE;
    case FaceVaryingInterpolation::kCornersOnly:
      return sdc::Options::FVAR_LINEAR_CORNERS_ONLY;
    case FaceVaryingInterpolation::kCornersPlus2:
      return sdc::Options::FVAR_LINEAR_CORNERS_PLUS2;
    case FaceVaryingInterpolation::kBoundaries:
      return sdc::Options::FVAR_LINEAR_BOUNDARIES;
    case FaceVaryingInterpolation::kAll:
      return sdc::Options::FVAR_LINEAR_ALL;
    case FaceVaryingInterpolation::kCornersPlus1:
      break;
  }
  return sdc::Options::FVAR_LINEAR_CORNERS_PLUS1;
}

// The rules `cage` is refined by, as OpenSubdiv takes them: its boundary,
// face-varying, creasing and triangle rules.
sdc::Options OptionsOf(const Cage& cage) {
  sdc::Options options;
  options.SetVtxBoundaryInterpolation(BoundaryOf(cage.boundary));
  options.SetFVarLinearInterpolation(FaceVaryingOf(cage.face_varying));
  options.SetCreasingMethod(cage.creasing == Creasing::kChaikin
                                ? sdc::Options::CREASE_CHAIKIN
                                : sdc::Options::CREASE_UNIFORM);
  options.SetTriangleSubdivision(cage.triangles == TriangleSubdivision::kSmooth
                                     ? sdc::Options::TRI_SUB_SMOOTH
                                     : sdc::Options::TRI_SUB_CATMARK);
  return options;
}

// `values` as OpenSubdiv's signed indices. CreateRefiner has checked that
// they fit in an int.
std::vector<int> AsInts(std::span<const std::uint32_t> values) {
  std::vector<int> ints;
  ints.reserve(values.size());
  for (const std::uint32_t value : values) {
    ints.push_back(static_cast<int>(value));
  }
  return ints;
}

// The arrays a TopologyDescriptor points into, and the descriptor. The
// descriptor holds raw pointers into the vectors, so they live together and
// must not grow once described.
struct Descriptor {
  // The cage's face_vertex_counts, as ints.
  std::vector<int> counts;
  // The cage's face_vertex_indices, as ints.
  std::vector<int> indices;
  // The cage's holes, as ints.
  std::vector<int> holes;
  // Two point indices per crease, flattened.
  std::vector<int> crease_points;
  // The sharpness of each crease.
  std::vector<float> crease_weights;
  // The point index of each corner.
  std::vector<int> corner_points;
  // The sharpness of each corner.
  std::vector<float> corner_weights;
  // Per face-varying channel, the value index of each face-vertex.
  std::vector<std::vector<int>> value_indices;
  // One per face-varying channel, pointing into `value_indices`.
  std::vector<far::TopologyDescriptor::FVarChannel> channels;
  // What Far builds its topology from.
  far::TopologyDescriptor descriptor;
};

// Fills `arrays` with the creases and corners of `cage`.
void DescribeSharpness(const Cage& cage, Descriptor& arrays) {
  for (const Crease& crease : cage.creases) {
    arrays.crease_points.push_back(static_cast<int>(crease.from));
    arrays.crease_points.push_back(static_cast<int>(crease.to));
    arrays.crease_weights.push_back(crease.sharpness);
  }
  for (const Corner& corner : cage.corners) {
    arrays.corner_points.push_back(static_cast<int>(corner.point));
    arrays.corner_weights.push_back(corner.sharpness);
  }
  far::TopologyDescriptor& descriptor = arrays.descriptor;
  descriptor.numCreases = static_cast<int>(cage.creases.size());
  descriptor.creaseVertexIndexPairs = arrays.crease_points.data();
  descriptor.creaseWeights = arrays.crease_weights.data();
  descriptor.numCorners = static_cast<int>(cage.corners.size());
  descriptor.cornerVertexIndices = arrays.corner_points.data();
  descriptor.cornerWeights = arrays.corner_weights.data();
}

// Fills `arrays` with the face-varying channels of `surface`, one per
// FaceVaryingValues: each a topology of its own over the same faces, whose
// face-vertices index its distinct values.
void DescribeFaceVarying(const Surface& surface, Descriptor& arrays) {
  for (const FaceVaryingValues& values : surface.face_varying) {
    arrays.value_indices.push_back(AsInts(values.indices));
  }
  // A second pass: the channels point into `value_indices`, which no longer
  // grows and so no longer moves.
  for (std::size_t channel = 0; channel < arrays.value_indices.size();
       ++channel) {
    const FaceVaryingValues& values = ElementOf(surface.face_varying, channel);
    far::TopologyDescriptor::FVarChannel described;
    described.numValues = static_cast<int>(values.values.size() /
                                           std::max(values.components, 1U));
    described.valueIndices = arrays.value_indices.at(channel).data();
    arrays.channels.push_back(described);
  }
  arrays.descriptor.numFVarChannels = static_cast<int>(arrays.channels.size());
  arrays.descriptor.fvarChannels = arrays.channels.data();
}

// Fills `arrays` with what OpenSubdiv refines `surface` from.
void Describe(const Surface& surface, Descriptor& arrays) {
  const Cage& cage = surface.cage;
  arrays.counts = AsInts(cage.face_vertex_counts);
  arrays.indices = AsInts(cage.face_vertex_indices);
  arrays.holes = AsInts(cage.holes);
  far::TopologyDescriptor& descriptor = arrays.descriptor;
  descriptor.numVertices = static_cast<int>(cage.points.size());
  descriptor.numFaces = static_cast<int>(arrays.counts.size());
  descriptor.numVertsPerFace = arrays.counts.data();
  descriptor.vertIndicesPerFace = arrays.indices.data();
  descriptor.numHoles = static_cast<int>(arrays.holes.size());
  descriptor.holeIndices = arrays.holes.data();
  descriptor.isLeftHanded = cage.orientation == Orientation::kLeftHanded;
  DescribeSharpness(cage, arrays);
  DescribeFaceVarying(surface, arrays);
}

// The topology of `surface`, for OpenSubdiv to refine: its base level, the
// cage itself, refined no further. Fails for a Loop cage with a face that
// is not a triangle, for a cage whose indices do not fit in an int, and
// when Far rejects the topology.
std::expected<std::unique_ptr<far::TopologyRefiner>, std::string> CreateRefiner(
    const Surface& surface) {
  const Cage& cage = surface.cage;
  if (cage.scheme == Scheme::kLoop) {
    const auto polygon =
        std::ranges::find_if(cage.face_vertex_counts,
                             [](std::uint32_t count) { return count != 3; });
    if (polygon != cage.face_vertex_counts.end()) {
      return std::unexpected(std::format(
          "loop subdivision of a face of {} vertices, not a triangle",
          *polygon));
    }
  }
  if (cage.points.size() > std::numeric_limits<int>::max() ||
      cage.face_vertex_indices.size() > std::numeric_limits<int>::max()) {
    return std::unexpected(std::string("too large to subdivide"));
  }
  // Far copies what it needs, so `arrays` may go once the refiner exists.
  Descriptor arrays;
  Describe(surface, arrays);
  using Factory = far::TopologyRefinerFactory<far::TopologyDescriptor>;
  std::unique_ptr<far::TopologyRefiner> refiner(Factory::Create(
      arrays.descriptor,
      Factory::Options(SchemeOf(cage.scheme), OptionsOf(cage))));
  if (refiner == nullptr) {
    return std::unexpected(std::string("OpenSubdiv rejects its topology"));
  }
  return refiner;
}

// The limit stencil of a point of a face's surface: the weight of each of
// its control points, for its position and its derivatives. With wᵢ(u, v)
// the weights, S = Σ wᵢ Cᵢ, ∂S/∂u = Σ (∂wᵢ/∂u) Cᵢ and ∂S/∂v likewise, for
// any data Cᵢ given per control point. Evaluated once per (u, v), it serves
// the points at the frame, at every motion sample and every primvar given
// per point. Its vectors are reused from face to face.
class Stencil {
 public:
  // Takes the control points of `surface`: the indices, into the cage's
  // points or a channel's values, of the points its limit depends on.
  void Bind(const FaceSurface& surface) {
    const auto count = static_cast<std::size_t>(surface.GetNumControlPoints());
    controls_.resize(count);
    position_.resize(count);
    du_.resize(count);
    dv_.resize(count);
    static_cast<void>(surface.GetControlPointIndices(controls_.data()));
  }

  // Evaluates the stencil of the bound `surface` at `parameter`: the weights
  // wᵢ, ∂wᵢ/∂u and ∂wᵢ/∂v at that (u, v).
  void At(const FaceSurface& surface, const Uv& parameter) {
    static_cast<void>(surface.EvaluateStencil(
        parameter.data(), position_.data(), du_.data(), dv_.data()));
  }

  // The point of the limit surface over `points`, S = Σ wᵢ Cᵢ, in the
  // points' space and units.
  [[nodiscard]] device::Float3 Position(
      std::span<const device::Float3> points) const {
    return {.value = Weigh(position_, points), .padding = 0.0F};
  }

  // The unit normal, from the derivatives over `points`:
  // ∂S/∂u × ∂S/∂v normalized, on the front side for counterclockwise
  // (u, v). Not finite where the surface is degenerate, both derivatives
  // parallel or zero.
  [[nodiscard]] Imath::V3f Normal(
      std::span<const device::Float3> points) const {
    return Weigh(du_, points).cross(Weigh(dv_, points)).normalized();
  }

  // The weighted sum of `values`, `components` numbers per control point,
  // by the position weights: its first `components` numbers, the rest 0.
  [[nodiscard]] Value Weigh(std::span<const float> values,
                            std::uint32_t components) const {
    Value sum{};
    for (std::size_t component = 0; component < components; ++component) {
      for (std::size_t control = 0; control < controls_.size(); ++control) {
        const auto value =
            (static_cast<std::size_t>(controls_.at(control)) * components) +
            component;
        sum.at(component) += position_.at(control) * ElementOf(values, value);
      }
    }
    return sum;
  }

 private:
  // The weighted sum of the control points of `points` by `weights`: the
  // position weights or one of the derivatives'.
  [[nodiscard]] Imath::V3f Weigh(const std::vector<float>& weights,
                                 std::span<const device::Float3> points) const {
    Imath::V3f sum(0.0F);
    for (std::size_t control = 0; control < controls_.size(); ++control) {
      const float weight = weights.at(control);
      const Imath::V3f& point =
          ElementOf(points, static_cast<std::size_t>(controls_.at(control)))
              .value;
      sum.x += weight * point.x;
      sum.y += weight * point.y;
      sum.z += weight * point.z;
    }
    return sum;
  }

  // The control points' indices.
  std::vector<Index> controls_;
  // wᵢ, per control point.
  std::vector<float> position_;
  // ∂wᵢ/∂u, per control point.
  std::vector<float> du_;
  // ∂wᵢ/∂v, per control point.
  std::vector<float> dv_;
};

// The points an edge of the cage gives the faces that meet there: those a
// face made first, along it from the vertex `from`.
struct EdgePoints {
  // The first of the edge's inner points, which are consecutive; kNoPoint
  // until a face has made them.
  std::uint32_t first = kNoPoint;
  // The cage vertex the making face walked the edge from: a face that
  // walks it from the other end takes the points in reverse.
  Index from = -1;
};

// Whether a surface has values given per point that vary linearly, for
// which each face needs a varying surface besides its vertex one.
enum class Varying : std::uint8_t {
  // No linear point values: no varying surface is built.
  kAbsent,
  // At least one: each face builds its varying surface too.
  kPresent,
};

// What a thread works on faces with: its own surface factory, a face's
// surfaces and their stencils, and its tessellation, all reused from face
// to face by the faces that thread takes. Each face initializes every
// surface it reads anew, so what a workspace holds from an earlier face
// never reaches a later one.
//
// Each thread has a factory of its own because a factory's cache is not
// thread-safe, and one with a lock, shared by all, would serialize them on
// that lock: a Catmull-Clark triangle, or any face around an extraordinary
// vertex, is an irregular patch the factory looks up in its cache. A patch is
// built from its topology alone, so which factory builds it changes nothing in
// what is evaluated.
struct FaceWorkspace {
  // Starts a workspace for faces of `topology`, with `channels`
  // face-varying channels.
  FaceWorkspace(const far::TopologyRefiner& topology, std::size_t channels)
      : factory(topology, SurfaceFactory::Options()),
        face_varying(channels),
        face_varying_stencils(channels) {}

  // Builds the faces' surfaces from the topology, which outlives it.
  SurfaceFactory factory;
  // The limit surface of the points, which vertex primvars share.
  FaceSurface vertex;
  Stencil vertex_stencil;
  // Linear over the face, for varying primvars; invalid when there are
  // none.
  FaceSurface varying;
  Stencil varying_stencil;
  // One per face-varying channel, over that channel's own topology.
  std::vector<FaceSurface> face_varying;
  std::vector<Stencil> face_varying_stencils;
  // The face's tessellation coordinates, (u, v) two floats each: Bfr orders
  // the face's boundary first, from its first corner along its first edge
  // and on around the face, then its interior.
  std::vector<float> coords;
  // Three coordinate indices per triangle, counterclockwise in (u, v).
  std::vector<int> facets;
};

// The tessellation of one face in one round, as the serial walk over the
// faces needs it: its counts, the points of its boundary, and where its
// points, corners and triangles go in the Refinement. Its coordinates and
// triangles themselves are rebuilt where they are evaluated. Empty, with no
// coordinates, for a face that is not tessellated: a hole, a face with no
// limit surface, or one Bfr gives no valid pattern.
struct FaceTessellation {
  // The point of coordinate `coord`: an index into the Refinement's points.
  [[nodiscard]] std::uint32_t PointOf(std::size_t coord) const {
    return coord < boundary.size()
               ? boundary.at(coord)
               : first_interior +
                     static_cast<std::uint32_t>(coord - boundary.size());
  }

  // How many coordinates the face's pattern has, its boundary's and its
  // interior's together: one point or one corner each.
  std::size_t coords = 0;
  // How many triangles the face's pattern splits it into.
  std::size_t triangles = 0;
  // The count of inner coordinates of each edge of the face, in the order
  // of its edges: the edge's rate less one.
  std::vector<int> edge_coords;
  // The point of each boundary coordinate, in Bfr's order: the face's
  // first corner, the inner coordinates of its first edge, its second
  // corner, and on around the face.
  std::vector<std::uint32_t> boundary;
  // The boundary coordinates that are new points, increasing, as their
  // points' indices are.
  std::vector<std::size_t> made;
  // The point of its first interior coordinate: every interior coordinate
  // is a new point of this face's alone, and they are consecutive.
  std::uint32_t first_interior = 0;
  // The corner of its first coordinate: its corners are consecutive, one
  // per coordinate.
  std::uint32_t first_corner = 0;
  // The index of its first triangle in the Refinement: its triangles are
  // consecutive.
  std::size_t first_triangle = 0;
};

// Refines one surface: rates the cage's edges, tessellates every face, and
// cuts further while triangles are too long. Its per-face work runs in
// parallel on oneTBB's threads; only the points' indices are given out
// serially, face by face. It holds the surface and the topology by
// pointer; both outlive it.
class Refiner {
 public:
  // Starts every edge of `topology`'s cage at one segment, and builds varying
  // surfaces only when a primvar of `surface` needs them.
  Refiner(const Surface& surface UMBRA_LIFETIMEBOUND,
          const far::TopologyRefiner& topology UMBRA_LIFETIMEBOUND)
      : surface_(&surface),
        base_(&topology.GetLevel(0)),
        varying_(std::ranges::any_of(surface.point_values,
                                     [](const PointValues& values) {
                                       return values.smoothness ==
                                              Smoothness::kLinear;
                                     })
                     ? Varying::kPresent
                     : Varying::kAbsent),
        // Each thread's workspace is built from these on its first face; the
        // topology goes by reference, not copied.
        workspaces_(std::cref(topology), surface.face_varying.size()),
        edge_rates_(static_cast<std::size_t>(base_->GetNumEdges()), 1U),
        faces_(static_cast<std::size_t>(base_->GetNumFaces())) {}

  // Measures the edges of the cage on screen and gives each its rate: of
  // each face that has it, the edge's length along the limit surface, over
  // the face's target. An edge keeps the largest rate any face gives it.
  void RateEdges();
  // Tessellates every face at the edges' rates, from scratch: the output and
  // the shared points of a previous round are dropped.
  void Tessellate();
  // Cuts further the edges of the faces whose triangles are longer than
  // the dicing rate; gives the number of edges it cut finer.
  std::size_t CutFurther();
  // The refinement of the last Tessellate, moved out.
  [[nodiscard]] Refinement Take() { return std::move(out_); }
  // The segments of each cage edge, by Far's edge index.
  [[nodiscard]] std::span<const std::uint32_t> edge_rates() const
      UMBRA_LIFETIMEBOUND {
    return edge_rates_;
  }

 private:
  // The pixels a segment along an edge of `surface`'s face may span, so that
  // its triangles' edges stay within the dicing rate.
  [[nodiscard]] double Target(const FaceSurface& surface) const;
  // The rates the edges of `face` need for their lengths on screen, into
  // `rates`, one per edge in the face's order; nothing when the face has
  // no vertex surface.
  void RateFaceEdges(Index face, FaceWorkspace& workspace,
                     std::span<std::uint32_t> rates) const;
  // The length in pixels of edge `edge` of `workspace`'s bound vertex
  // surface: its limit curve as kEdgeSamples straight steps, in world space
  // through the closest viewpoint's transform, each measured by
  // PixelLength. `edge` is the edge's index within the face, from 0.
  [[nodiscard]] double EdgePixels(FaceWorkspace& workspace, int edge) const;
  // The pattern Bfr tessellates `face` with at its edges' rates, over its
  // vertex surface `surface`; invalid when Bfr cannot build it.
  [[nodiscard]] bfr::Tessellation Pattern(Index face,
                                          const FaceSurface& surface) const;
  // The counts of `face`'s pattern at its edges' rates, into
  // `tessellation`: its coordinates, triangles and inner coordinates per
  // edge; none when the face is not tessellated.
  void PatternFace(Index face, FaceWorkspace& workspace,
                   FaceTessellation& tessellation) const;
  // The rates of the edges of `face`, and its inner rates: two for a quad
  // (along u, along v), one for any other face. Bfr::Tessellation takes
  // them in that order.
  [[nodiscard]] std::vector<int> FaceRates(Index face,
                                           const FaceSurface& surface) const;
  // Gives each face its points, its first corner and its first triangle,
  // face by face, and sizes the output for them all.
  void AssignAll();
  // Gives each coordinate of `tessellation` its point: on the boundary,
  // those of the vertices and edges earlier faces made, or new ones from
  // `next`, the index of the next point; inside, new ones.
  void AssignPoints(Index face, FaceTessellation& tessellation,
                    std::uint32_t& next);
  // Gives the `count` inner coordinates of `edge`, which the face walks from
  // the cage vertex `from`, their points: those an earlier face made, in
  // the order this face walks them, or new ones from `next`.
  void AssignEdgePoints(Index edge, Index from, std::size_t count,
                        FaceTessellation& tessellation, std::uint32_t& next);
  // Makes the output, and frame_ when the points move, zeros for `points`
  // points, `corners` corners and `triangles` triangles.
  void Reset(std::size_t points, std::size_t corners, std::size_t triangles);
  // One job per array of the output, and frame_ when the points move, that
  // makes it zeros for `points` points, `corners` corners and `triangles`
  // triangles; the arrays of points per motion sample and of the primvars
  // must be there already.
  [[nodiscard]] std::vector<std::function<void()>> Sizings(
      std::size_t points, std::size_t corners, std::size_t triangles);
  // Evaluates the points `face` made and all its corners, and writes its
  // triangles, each where AssignAll placed it.
  void EvaluateFace(Index face, FaceWorkspace& workspace,
                    const FaceTessellation& tessellation);
  // Binds the vertex stencil to the face's vertex surface, initialized by
  // the caller, and builds and binds its varying and face-varying surfaces,
  // all in `workspace`.
  void InitSurfaces(Index face, FaceWorkspace& workspace) const;
  // Evaluates point `point` at `parameter` of the face whose workspace is
  // `workspace`, its vertex stencil evaluated there: its position at the
  // frame and each motion sample, its world position for measuring, and
  // its point values.
  void EvaluatePoint(FaceWorkspace& workspace, std::uint32_t point,
                     const Uv& parameter);
  // Evaluates corner `corner` at `parameter` of the face whose workspace is
  // `workspace`, its vertex stencil evaluated there: its normal and its
  // face-varying values, zeros for a channel with no surface on this face.
  void EvaluateCorner(FaceWorkspace& workspace, std::uint32_t corner,
                      const Uv& parameter);
  // Writes the triangles of `tessellation`, from its pattern's `facets`,
  // their corners and source face.
  void WriteTriangles(Index face, const FaceTessellation& tessellation,
                      std::span<const int> facets);
  // The longest edge in pixels of the triangles of `tessellation`, measured
  // on the evaluated points as the dicing rate is: from the closest
  // viewpoint, at the frame.
  [[nodiscard]] double LongestEdge(const FaceTessellation& tessellation) const;
  // The points at the frame, in object space: frame_, or the Refinement's
  // when they do not move.
  [[nodiscard]] std::span<const device::Float3> FramePoints() const {
    return surface_->cage.point_motion.empty()
               ? std::span<const device::Float3>(out_.points.front())
               : std::span<const device::Float3>(frame_);
  }

  // What is refined; outlives the refiner.
  const Surface* surface_;
  // The cage's topology in Far: its faces, edges and vertices by index.
  const far::TopologyLevel* base_;
  // Whether varying surfaces are needed.
  Varying varying_;
  // The workspace of each thread that works on faces.
  tbb::enumerable_thread_specific<FaceWorkspace> workspaces_;
  // The segments of each cage edge, by Far's edge index; 1 to kMaxEdgeRate.
  std::vector<std::uint32_t> edge_rates_;
  // Each face's tessellation in the current round, by Far's face index;
  // their vectors keep their memory from round to round.
  std::vector<FaceTessellation> faces_;
  // The point made at each cage vertex, or kNoPoint.
  std::vector<std::uint32_t> vertex_points_;
  // The points made along each cage edge.
  std::vector<EdgePoints> edge_points_;
  // The positions of the points at the frame, in object space, when the
  // points move within the shutter; empty otherwise, the frame's points
  // being the Refinement's own. What triangles are measured on.
  std::vector<device::Float3> frame_;
  // The longest triangle edge of each face, in pixels.
  std::vector<double> face_longest_;
  // What the last Tessellate made.
  Refinement out_;
};

double Refiner::Target(const FaceSurface& surface) const {
  // A triangle of a quad's tessellation has its diagonal for an edge, √2
  // times as long as its sides when the cells are square: the sides are
  // held to r / √2 so that the diagonal is held to r.
  const double rate = surface_->dicing.rate;
  return surface.GetParameterization().GetType() == bfr::Parameterization::TRI
             ? rate
             : rate / std::numbers::sqrt2;
}

double Refiner::EdgePixels(FaceWorkspace& workspace, int edge) const {
  const Dicing& dicing = surface_->dicing;
  const bfr::Parameterization parameterization =
      workspace.vertex.GetParameterization();
  double pixels = 0.0;
  Imath::V3d previous(0.0);
  // kEdgeSamples + 1 points from one end of the edge to the other, equally
  // spaced in the edge's parameter.
  for (int sample = 0; sample <= kEdgeSamples; ++sample) {
    Uv parameter{};
    parameterization.GetEdgeCoord(
        edge, static_cast<float>(sample) / static_cast<float>(kEdgeSamples),
        parameter.data());
    workspace.vertex_stencil.At(workspace.vertex, parameter);
    const Imath::V3d world = device::TransformPoint(
        dicing.viewpoint.object_to_world,
        Imath::V3d(
            workspace.vertex_stencil.Position(surface_->cage.points).value));
    if (sample > 0) {
      pixels +=
          PixelLength(dicing.scale, dicing.viewpoint.eye, previous, world);
    }
    previous = world;
  }
  return pixels;
}

void Refiner::RateFaceEdges(Index face, FaceWorkspace& workspace,
                            std::span<std::uint32_t> rates) const {
  if (!workspace.factory.InitVertexSurface(face, &workspace.vertex)) {
    return;
  }
  workspace.vertex_stencil.Bind(workspace.vertex);
  const double target = Target(workspace.vertex);
  // Far's face edges are in the order of the face's vertices, as the
  // parameterization's edges are, so edge i of the face is edge i of its
  // parameterization.
  int edge = 0;
  for (std::uint32_t& rate : rates) {
    rate = EdgeRate(EdgePixels(workspace, edge), target);
    ++edge;
  }
}

void Refiner::RateEdges() {
  // Each face measures its own edges into its own slots, in parallel; the
  // largest of each edge's rates is then taken serially. Taking a maximum
  // is exact, so the rates do not depend on the order.
  const auto faces = static_cast<std::size_t>(base_->GetNumFaces());
  std::vector<std::size_t> first(faces + 1, 0);
  for (std::size_t face = 0; face < faces; ++face) {
    first.at(face + 1) =
        first.at(face) +
        static_cast<std::size_t>(
            base_->GetFaceEdges(static_cast<Index>(face)).size());
  }
  std::vector<std::uint32_t> rates(first.back(), 1U);
  tbb::parallel_for(Index{0}, base_->GetNumFaces(), [&](Index face) {
    // Holes, and boundary faces under kNone, have no surface to measure.
    FaceWorkspace& workspace = workspaces_.local();
    if (workspace.factory.FaceHasLimitSurface(face)) {
      const auto index = static_cast<std::size_t>(face);
      RateFaceEdges(
          face, workspace,
          std::span(rates).subspan(first.at(index),
                                   first.at(index + 1) - first.at(index)));
    }
  });
  for (Index face = 0; face < base_->GetNumFaces(); ++face) {
    const std::size_t from = first.at(static_cast<std::size_t>(face));
    std::size_t slot = from;
    for (const Index edge : base_->GetFaceEdges(face)) {
      std::uint32_t& rate = edge_rates_.at(static_cast<std::size_t>(edge));
      rate = std::max(rate, rates.at(slot));
      ++slot;
    }
  }
}

std::vector<int> Refiner::FaceRates(Index face,
                                    const FaceSurface& surface) const {
  const ConstIndexArray edges = base_->GetFaceEdges(face);
  std::vector<int> rates;
  rates.reserve(static_cast<std::size_t>(edges.size()) + 2);
  for (const Index edge : edges) {
    rates.push_back(
        static_cast<int>(edge_rates_.at(static_cast<std::size_t>(edge))));
  }
  // Inner rates as fine as the finest edge across: the average OpenSubdiv
  // infers would leave the inner triangles longer than the edges'.
  if (surface.GetParameterization().GetType() == bfr::Parameterization::QUAD) {
    const int across_u = std::max(rates.at(0), rates.at(2));
    const int across_v = std::max(rates.at(1), rates.at(3));
    rates.push_back(across_u);
    rates.push_back(across_v);
  } else {
    rates.push_back(std::ranges::max(rates));
  }
  return rates;
}

bfr::Tessellation Refiner::Pattern(Index face,
                                   const FaceSurface& surface) const {
  const std::vector<int> rates = FaceRates(face, surface);
  // Triangles only, which is what devices take.
  bfr::Tessellation::Options options;
  options.SetFacetSize(3);
  return {surface.GetParameterization(), static_cast<int>(rates.size()),
          rates.data(), options};
}

void Refiner::PatternFace(Index face, FaceWorkspace& workspace,
                          FaceTessellation& tessellation) const {
  tessellation.coords = 0;
  tessellation.triangles = 0;
  tessellation.first_triangle = 0;
  tessellation.edge_coords.clear();
  if (!workspace.factory.FaceHasLimitSurface(face) ||
      !workspace.factory.InitVertexSurface(face, &workspace.vertex)) {
    return;
  }
  const bfr::Tessellation pattern = Pattern(face, workspace.vertex);
  if (!pattern.IsValid()) {
    return;
  }
  tessellation.coords = static_cast<std::size_t>(pattern.GetNumCoords());
  tessellation.triangles = static_cast<std::size_t>(pattern.GetNumFacets());
  const int edges = base_->GetFaceEdges(face).size();
  for (int edge = 0; edge < edges; ++edge) {
    tessellation.edge_coords.push_back(pattern.GetNumEdgeCoords(edge));
  }
}

void Refiner::AssignEdgePoints(Index edge, Index from, std::size_t count,
                               FaceTessellation& tessellation,
                               std::uint32_t& next) {
  EdgePoints& shared = edge_points_.at(static_cast<std::size_t>(edge));
  const std::size_t coord = tessellation.boundary.size();
  // The first face along the edge makes its points, consecutively.
  if (shared.first == kNoPoint) {
    shared.first = next;
    shared.from = from;
    for (std::size_t along = 0; along < count; ++along) {
      tessellation.made.push_back(coord + along);
      tessellation.boundary.push_back(next++);
    }
    return;
  }
  // A face on the other side of the edge walks it the other way.
  const bool reversed = shared.from != from;
  for (std::size_t along = 0; along < count; ++along) {
    const std::size_t offset = reversed ? count - 1 - along : along;
    tessellation.boundary.push_back(shared.first +
                                    static_cast<std::uint32_t>(offset));
  }
}

void Refiner::AssignPoints(Index face, FaceTessellation& tessellation,
                           std::uint32_t& next) {
  const ConstIndexArray vertices = base_->GetFaceVertices(face);
  const ConstIndexArray edges = base_->GetFaceEdges(face);
  tessellation.boundary.clear();
  tessellation.made.clear();
  // Bfr's boundary coordinates go corner, then that corner's edge's inner
  // points, around the face: edge i runs from vertex i to vertex i + 1.
  for (const auto [vertex, edge, count] :
       std::views::zip(vertices, edges, tessellation.edge_coords)) {
    std::uint32_t& shared = vertex_points_.at(static_cast<std::size_t>(vertex));
    if (shared == kNoPoint) {
      tessellation.made.push_back(tessellation.boundary.size());
      shared = next++;
    }
    tessellation.boundary.push_back(shared);
    AssignEdgePoints(edge, vertex, static_cast<std::size_t>(count),
                     tessellation, next);
  }
  // The interior coordinates are this face's alone, and follow its
  // boundary's new points.
  tessellation.first_interior = next;
  next += static_cast<std::uint32_t>(tessellation.coords -
                                     tessellation.boundary.size());
}

// Makes `values` `size` zeros. Memory a previous round touched is reused,
// which zeroes fast; a larger array is allocated anew, at exactly `size`,
// rather than grown, which would copy the old values only for them to be
// overwritten, and leave room the Refinement would hold on to.
template <typename T>
void Zeros(std::size_t size, std::vector<T>& values) {
  if (size > values.capacity()) {
    values = std::vector<T>(size);
    return;
  }
  values.assign(size, T{});
}

// One job per array of `arrays` that makes it zeros for `count` values of
// the primvar of `given` at the same index, its components each.
template <typename Given>
std::vector<std::function<void()>> PrimvarSizings(
    std::span<const Given> given, std::size_t count,
    std::vector<std::vector<float>>& arrays) {
  std::vector<std::function<void()>> sizings;
  sizings.reserve(arrays.size());
  for (std::size_t index = 0; index < arrays.size(); ++index) {
    const std::size_t size = count * ElementOf(given, index).components;
    sizings.emplace_back(
        [&values = arrays.at(index), size] { Zeros(size, values); });
  }
  return sizings;
}

std::vector<std::function<void()>> Refiner::Sizings(std::size_t points,
                                                    std::size_t corners,
                                                    std::size_t triangles) {
  const Surface& surface = *surface_;
  std::vector<std::function<void()>> sizings;
  sizings.reserve(out_.points.size() + out_.point_values.size() +
                  out_.face_varying.size() + 5);
  for (std::vector<device::Float3>& sample : out_.points) {
    sizings.emplace_back([&sample, points] { Zeros(points, sample); });
  }
  sizings.emplace_back([this, triangles] { Zeros(triangles, out_.triangles); });
  sizings.emplace_back(
      [this, triangles] { Zeros(triangles, out_.source_faces); });
  sizings.emplace_back(
      [this, triangles] { Zeros(triangles * 3, out_.corners); });
  sizings.emplace_back([this, corners] { Zeros(corners * 3, out_.normals); });
  if (!surface.cage.point_motion.empty()) {
    sizings.emplace_back([this, points] { Zeros(points, frame_); });
  }
  std::ranges::move(
      PrimvarSizings(surface.point_values, points, out_.point_values),
      std::back_inserter(sizings));
  std::ranges::move(
      PrimvarSizings(surface.face_varying, corners, out_.face_varying),
      std::back_inserter(sizings));
  return sizings;
}

void Refiner::Reset(std::size_t points, std::size_t corners,
                    std::size_t triangles) {
  const Surface& surface = *surface_;
  // One array of points per motion sample, or one at the frame.
  out_.points.resize(
      std::max<std::size_t>(surface.cage.point_motion.size(), 1));
  out_.point_values.resize(surface.point_values.size());
  out_.face_varying.resize(surface.face_varying.size());
  face_longest_.assign(faces_.size(), 0.0);
  // The arrays of a large surface run to gigabytes, which take a while to
  // zero: each is sized on a thread of its own.
  const std::vector<std::function<void()>> sizings =
      Sizings(points, corners, triangles);
  tbb::parallel_for(std::size_t{0}, sizings.size(),
                    [&](std::size_t sizing) { sizings.at(sizing)(); });
}

void Refiner::AssignAll() {
  vertex_points_.assign(static_cast<std::size_t>(base_->GetNumVertices()),
                        kNoPoint);
  edge_points_.assign(static_cast<std::size_t>(base_->GetNumEdges()), {});
  // Face by face in index order, as if the faces were tessellated one after
  // another: the first face to reach a vertex or an edge of the cage makes
  // its points, so every index depends on the faces' order alone, never on
  // which thread finished first.
  std::uint32_t points = 0;
  std::size_t corners = 0;
  std::size_t triangles = 0;
  for (Index face = 0; face < base_->GetNumFaces(); ++face) {
    FaceTessellation& tessellation = faces_.at(static_cast<std::size_t>(face));
    if (tessellation.coords == 0) {
      continue;
    }
    AssignPoints(face, tessellation, points);
    tessellation.first_corner = static_cast<std::uint32_t>(corners);
    tessellation.first_triangle = triangles;
    corners += tessellation.coords;
    triangles += tessellation.triangles;
  }
  Reset(points, corners, triangles);
}

// A varying or face-varying surface that fails to build on this face is
// left invalid, and its values are zeros.
void Refiner::InitSurfaces(Index face, FaceWorkspace& workspace) const {
  workspace.vertex_stencil.Bind(workspace.vertex);
  if (varying_ == Varying::kPresent &&
      workspace.factory.InitVaryingSurface(face, &workspace.varying)) {
    workspace.varying_stencil.Bind(workspace.varying);
  }
  for (std::size_t channel = 0; channel < workspace.face_varying.size();
       ++channel) {
    FaceSurface& surface = workspace.face_varying.at(channel);
    if (workspace.factory.InitFaceVaryingSurface(
            face, &surface, static_cast<SurfaceFactory::FVarID>(channel))) {
      workspace.face_varying_stencils.at(channel).Bind(surface);
    }
  }
}

// Copies the first `components` numbers of `value` into slot `slot` of
// `out`, `components` numbers per slot.
void Store(const Value& value, std::uint32_t components, std::size_t slot,
           std::vector<float>& out) {
  std::ranges::copy(std::span(value).first(components),
                    std::span(out).subspan(slot * components).begin());
}

void Refiner::EvaluatePoint(FaceWorkspace& workspace, std::uint32_t point,
                            const Uv& parameter) {
  const bool varying = workspace.varying.IsValid();
  if (varying) {
    workspace.varying_stencil.At(workspace.varying, parameter);
  }
  const Cage& cage = surface_->cage;
  const Stencil& stencil = workspace.vertex_stencil;
  const device::Float3 frame = stencil.Position(cage.points);
  // The stencil depends only on (u, v), not on where the cage's points are,
  // so one evaluation places the point at every motion sample.
  if (cage.point_motion.empty()) {
    out_.points.front().at(point) = frame;
  } else {
    frame_.at(point) = frame;
  }
  for (std::size_t sample = 0; sample < cage.point_motion.size(); ++sample) {
    out_.points.at(sample).at(point) =
        stencil.Position(ElementOf(cage.point_motion, sample));
  }
  for (std::size_t index = 0; index < surface_->point_values.size(); ++index) {
    const PointValues& values = ElementOf(surface_->point_values, index);
    // Vertex primvars follow the points' limit stencil; varying ones the
    // linear one, and stay zeros where the face has none.
    if (values.smoothness == Smoothness::kLinear && !varying) {
      continue;
    }
    const Stencil& weights = values.smoothness == Smoothness::kLinear
                                 ? workspace.varying_stencil
                                 : stencil;
    Store(weights.Weigh(values.values, values.components), values.components,
          point, out_.point_values.at(index));
  }
}

void Refiner::EvaluateCorner(FaceWorkspace& workspace, std::uint32_t corner,
                             const Uv& parameter) {
  // The normal is the limit surface's own, from the frame's cage, not an
  // average of the triangles': it is smooth where the surface is, and
  // differs on either side of a crease since each face evaluates its own.
  const Imath::V3f normal =
      workspace.vertex_stencil.Normal(surface_->cage.points);
  std::ranges::copy(std::array{normal.x, normal.y, normal.z},
                    std::span(out_.normals)
                        .subspan(static_cast<std::size_t>(corner) * 3, 3)
                        .begin());
  for (std::size_t channel = 0; channel < workspace.face_varying.size();
       ++channel) {
    const FaceSurface& surface = workspace.face_varying.at(channel);
    // Left at the zeros Reset wrote.
    if (!surface.IsValid()) {
      continue;
    }
    const FaceVaryingValues& values =
        ElementOf(surface_->face_varying, channel);
    Stencil& stencil = workspace.face_varying_stencils.at(channel);
    stencil.At(surface, parameter);
    Store(stencil.Weigh(values.values, values.components), values.components,
          corner, out_.face_varying.at(channel));
  }
}

void Refiner::WriteTriangles(Index face, const FaceTessellation& tessellation,
                             std::span<const int> facets) {
  std::size_t triangle = tessellation.first_triangle;
  for (std::size_t facet = 0; facet + 2 < facets.size(); facet += 3) {
    device::Triangle& points = out_.triangles.at(triangle);
    for (std::size_t vertex = 0; vertex < 3; ++vertex) {
      const auto coord =
          static_cast<std::size_t>(ElementOf(facets, facet + vertex));
      points.at(vertex) = tessellation.PointOf(coord);
      out_.corners.at((triangle * 3) + vertex) =
          tessellation.first_corner + static_cast<std::uint32_t>(coord);
    }
    out_.source_faces.at(triangle) = static_cast<std::uint32_t>(face);
    ++triangle;
  }
}

void Refiner::EvaluateFace(Index face, FaceWorkspace& workspace,
                           const FaceTessellation& tessellation) {
  // PatternFace built this surface and its pattern already, on whichever
  // thread took the face then, and kept only their counts; both are built
  // again on this one, alike, since the rates have not changed.
  if (!workspace.factory.InitVertexSurface(face, &workspace.vertex)) {
    return;
  }
  InitSurfaces(face, workspace);
  const bfr::Tessellation pattern = Pattern(face, workspace.vertex);
  workspace.coords.resize(tessellation.coords * 2);
  static_cast<void>(pattern.GetCoords(workspace.coords.data()));
  workspace.facets.resize(tessellation.triangles * 3);
  static_cast<void>(pattern.GetFacets(workspace.facets.data()));
  // Only the coordinates that are new points are evaluated as points;
  // every coordinate is a corner. `made` is increasing, so one cursor walks
  // it alongside the boundary's coordinates.
  auto made = tessellation.made.begin();
  for (std::size_t coord = 0; coord < tessellation.coords; ++coord) {
    const Uv parameter{
        workspace.coords.at(coord * 2),
        workspace.coords.at((coord * 2) + 1),
    };
    workspace.vertex_stencil.At(workspace.vertex, parameter);
    const bool interior = coord >= tessellation.boundary.size();
    if (interior || (made != tessellation.made.end() && *made == coord)) {
      EvaluatePoint(workspace, tessellation.PointOf(coord), parameter);
      made += interior ? 0 : 1;
    }
    EvaluateCorner(
        workspace,
        tessellation.first_corner + static_cast<std::uint32_t>(coord),
        parameter);
  }
  WriteTriangles(face, tessellation, workspace.facets);
}

double Refiner::LongestEdge(const FaceTessellation& tessellation) const {
  const Dicing& dicing = surface_->dicing;
  const std::span<const device::Float3> frame = FramePoints();
  double longest = 0.0;
  for (const device::Triangle& triangle :
       std::span(out_.triangles)
           .subspan(tessellation.first_triangle, tessellation.triangles)) {
    // The corners in world space, in meters, through the closest
    // viewpoint's transform.
    std::array<Imath::V3d, 3> world{};
    for (std::size_t vertex = 0; vertex < 3; ++vertex) {
      world.at(vertex) = device::TransformPoint(
          dicing.viewpoint.object_to_world,
          Imath::V3d(ElementOf(frame, triangle.at(vertex)).value));
    }
    for (std::size_t edge = 0; edge < 3; ++edge) {
      longest = std::max(longest,
                         PixelLength(dicing.scale, dicing.viewpoint.eye,
                                     world.at(edge), world.at((edge + 1) % 3)));
    }
  }
  return longest;
}

void Refiner::Tessellate() {
  // In parallel: each face's pattern, from its edges' rates alone.
  tbb::parallel_for(Index{0}, base_->GetNumFaces(), [&](Index face) {
    PatternFace(face, workspaces_.local(),
                faces_.at(static_cast<std::size_t>(face)));
  });
  // Serially: the points' indices, a cheap walk over the faces.
  AssignAll();
  // In parallel: the points and corners on the limit surface, each written
  // to the place AssignAll gave it, which no other face writes.
  tbb::parallel_for(Index{0}, base_->GetNumFaces(), [&](Index face) {
    const FaceTessellation& tessellation =
        faces_.at(static_cast<std::size_t>(face));
    if (tessellation.coords != 0) {
      EvaluateFace(face, workspaces_.local(), tessellation);
    }
  });
  // In parallel, once every point is placed (a face's shared points may be
  // another's to evaluate): the triangles' lengths on screen.
  tbb::parallel_for(Index{0}, base_->GetNumFaces(), [&](Index face) {
    const auto index = static_cast<std::size_t>(face);
    face_longest_.at(index) = LongestEdge(faces_.at(index));
  });
  // The longest edge of all faces: what the caller reports against the rate.
  out_.longest_edge = std::ranges::fold_left(
      face_longest_, 0.0,
      [](double longest, double length) { return std::max(longest, length); });
}

std::size_t Refiner::CutFurther() {
  const double rate = surface_->dicing.rate;
  std::size_t cut = 0;
  for (Index face = 0; face < base_->GetNumFaces(); ++face) {
    const double longest = face_longest_.at(static_cast<std::size_t>(face));
    if (longest <= rate) {
      continue;
    }
    // Scale every edge of the face by L / r: n segments whose triangles
    // reached L pixels become ⌈n L / r⌉, which brings them to about r. The
    // edges are shared, so the neighbouring faces get finer too.
    for (const Index edge : base_->GetFaceEdges(face)) {
      std::uint32_t& edge_rate = edge_rates_.at(static_cast<std::size_t>(edge));
      const std::uint32_t finer =
          EdgeRate(static_cast<double>(edge_rate) * longest, rate);
      cut += finer > edge_rate ? 1U : 0U;
      edge_rate = std::max(edge_rate, finer);
    }
  }
  return cut;
}

// The statistics of a refinement of `cage` that cut its edges into
// `edge_rates` segments in `rounds` tessellations.
RefineStatistics StatisticsOf(const Cage& cage,
                              std::span<const std::uint32_t> edge_rates,
                              std::uint32_t rounds) {
  std::vector<bool> holes(cage.face_vertex_counts.size(), false);
  for (const std::uint32_t hole : cage.holes) {
    if (hole < holes.size()) {
      holes.at(hole) = true;
    }
  }
  std::uint64_t cage_triangles = 0;
  for (const auto& [count, hole] :
       std::views::zip(cage.face_vertex_counts, holes)) {
    cage_triangles += hole || count < 3 ? 0U : count - 2U;
  }
  const auto [least, most] = edge_rates.empty()
                                 ? std::pair<std::uint32_t, std::uint32_t>(1, 1)
                                 : std::pair(std::ranges::min(edge_rates),
                                             std::ranges::max(edge_rates));
  return {
      .faces = static_cast<std::uint32_t>(cage.face_vertex_counts.size()),
      .cage_triangles = cage_triangles,
      .min_edge_rate = least,
      .max_edge_rate = most,
      .rounds = rounds,
  };
}

}  // namespace

std::expected<Refinement, std::string> Refine(const Surface& surface) {
  auto topology = CreateRefiner(surface);
  if (!topology.has_value()) {
    return std::unexpected(std::move(topology.error()));
  }
  Refiner refiner(surface, **topology);
  refiner.RateEdges();
  refiner.Tessellate();
  // Stop once a round cuts no edge finer: every face is within the rate, or
  // its edges are at kMaxEdgeRate already.
  int rounds = 1;
  for (; rounds < kMaxRounds && refiner.CutFurther() > 0; ++rounds) {
    refiner.Tessellate();
  }
  Refinement refinement = refiner.Take();
  refinement.statistics = StatisticsOf(surface.cage, refiner.edge_rates(),
                                       static_cast<std::uint32_t>(rounds));
  return refinement;
}

}  // namespace umbra::delegate::internal::subdivision
