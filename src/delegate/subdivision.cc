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
//    two faces keeps the larger of their rates, so both cut it alike.
// 3. Tessellate cuts each face into triangles in its (u, v) parameters at
//    those rates (Bfr::Tessellation), its inner rates as fine as its
//    finest edges. A point at a vertex or along an edge of the cage is made
//    once, by the first face that reaches it, and reused, walked in reverse
//    when needed, by every other face: the surface is watertight.
// 4. Each new point is evaluated on the limit surface through its stencil,
//    at the frame and at every motion sample, and so are the primvars given
//    per point. Each corner of each face (every tessellation coordinate of
//    the face, shared point or not) gets its own normal and face-varying
//    values, so that they may differ across a crease or a seam.
// 5. Each triangle's edges are measured in pixels. CutFurther raises the
//    rates of the edges of any face whose longest triangle edge L exceeds
//    the dicing rate r, scaling each by L / r, and Tessellate runs again,
//    for at most kMaxRounds tessellations in all.
//
// The tessellation, not a refinement level, is what adapts to the screen:
// OpenSubdiv evaluates the limit surface at any (u, v), so each edge gets
// exactly the segments its size needs and faces of different rates still
// meet edge to edge.

#include "subdivision.h"

#include <Imath/ImathVec.h>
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
// varying or face-varying data.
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

// Appends the first `components` numbers of `value` to `out`.
void Append(const Value& value, std::uint32_t components,
            std::vector<float>& out) {
  out.insert(out.end(), value.begin(),
             std::next(value.begin(), static_cast<std::ptrdiff_t>(components)));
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

// The surfaces of a face, and their stencils, reused from face to face.
struct FaceSurfaces {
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
};

// The tessellation of one face: its coordinates and triangles, and the point
// of each coordinate.
struct FaceTessellation {
  // (u, v) of each coordinate, two floats each: Bfr orders the face's
  // corners first, then the inner points of each edge, then its interior.
  std::vector<float> coords;
  // Three coordinate indices per triangle, counterclockwise in (u, v).
  std::vector<int> facets;
  // The point of each coordinate: an index into the Refinement's points.
  std::vector<std::uint32_t> points;
  // The coordinates that are new points, in the order of their indices.
  std::vector<std::size_t> made;
};

// Refines one surface: rates the cage's edges, tessellates every face, and
// cuts further while triangles are too long. It holds the surface and the
// topology by pointer; both outlive it.
class Refiner {
 public:
  // Starts every edge of `topology`'s cage at one segment, and builds varying
  // surfaces only when a primvar of `surface` needs them.
  Refiner(const Surface& surface UMBRA_LIFETIMEBOUND,
          const far::TopologyRefiner& topology UMBRA_LIFETIMEBOUND)
      : surface_(&surface),
        base_(&topology.GetLevel(0)),
        factory_(topology, SurfaceFactory::Options()),
        varying_(std::ranges::any_of(surface.point_values,
                                     [](const PointValues& values) {
                                       return values.smoothness ==
                                              Smoothness::kLinear;
                                     })
                     ? Varying::kPresent
                     : Varying::kAbsent),
        edge_rates_(static_cast<std::size_t>(base_->GetNumEdges()), 1U) {
    surfaces_.face_varying.resize(surface.face_varying.size());
    surfaces_.face_varying_stencils.resize(surface.face_varying.size());
  }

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
  // Raises the rates of the edges of `face` to what their lengths on screen
  // need; nothing when the face has no vertex surface.
  void RateFaceEdges(Index face);
  // The length in pixels of edge `edge` of the bound vertex surface: its
  // limit curve as kEdgeSamples straight steps, in world space through the
  // closest viewpoint's transform, each measured by PixelLength. `edge` is
  // the edge's index within the face, from 0.
  [[nodiscard]] double EdgePixels(int edge);
  // Clears the output and the shared points, and sizes them for the cage.
  void Reset();
  // Tessellates `face`: its pattern from its rates, its points, their
  // evaluation and its triangles.
  void TessellateFace(Index face);
  // The rates of the edges of `face`, and its inner rates: two for a quad
  // (along u, along v), one for any other face. Bfr::Tessellation takes
  // them in that order.
  [[nodiscard]] std::vector<int> FaceRates(Index face,
                                           const FaceSurface& surface) const;
  // Gives each coordinate of `tessellation` its point: those of the
  // vertices and edges other faces made, or new ones.
  void AssignPoints(Index face, const bfr::Tessellation& pattern,
                    FaceTessellation& tessellation);
  // Gives the `count` inner coordinates of `edge`, which the face walks from
  // the cage vertex `from`, their points: those another face made, in the
  // order this face walks them, or new ones.
  void AssignEdgePoints(Index edge, Index from, std::size_t count,
                        FaceTessellation& tessellation);
  // The index of a new point for coordinate `coord`, after the points made
  // so far and those this face has made; records `coord` for evaluation.
  std::uint32_t NewPoint(std::size_t coord, FaceTessellation& tessellation);
  // Evaluates the new points and the corners of `tessellation`.
  void Evaluate(Index face, const FaceTessellation& tessellation);
  // Evaluates point `point` at `parameter` of the bound face, whose vertex
  // stencil is evaluated there: its position at the frame and each motion
  // sample, its world position for measuring, and its point values.
  void EvaluatePoint(std::uint32_t point, const Uv& parameter);
  // Makes room for `count` more points.
  void GrowPoints(std::size_t count);
  // Appends one corner at `parameter` of the bound face, whose vertex
  // stencil is evaluated there: its normal and its face-varying values,
  // zeros for a channel with no surface on this face.
  void EvaluateCorner(const Uv& parameter);
  // Binds the vertex stencil to the face's vertex surface, initialized by
  // the caller, and builds and binds its varying and face-varying surfaces.
  void InitSurfaces(Index face);
  // Appends the triangles of `tessellation`, their corners and source face,
  // and records the longest of their edges in pixels for `face`.
  void AddTriangles(Index face, const FaceTessellation& tessellation);

  // What is refined; outlives the refiner.
  const Surface* surface_;
  // The cage's topology in Far: its faces, edges and vertices by index.
  const far::TopologyLevel* base_;
  // Builds each face's limit surfaces from the topology.
  SurfaceFactory factory_;
  // Whether varying surfaces are needed.
  Varying varying_;
  // The current face's surfaces.
  FaceSurfaces surfaces_;
  // The segments of each cage edge, by Far's edge index; 1 to kMaxEdgeRate.
  std::vector<std::uint32_t> edge_rates_;
  // The point made at each cage vertex, or kNoPoint.
  std::vector<std::uint32_t> vertex_points_;
  // The points made along each cage edge.
  std::vector<EdgePoints> edge_points_;
  // The positions of the points at the frame, in object space, from which
  // world_ is placed.
  std::vector<device::Float3> frame_;
  // The positions of the points at the frame in world space, through the
  // closest viewpoint's transform, in meters: what triangles are measured
  // on.
  std::vector<Imath::V3d> world_;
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

double Refiner::EdgePixels(int edge) {
  const Dicing& dicing = surface_->dicing;
  const bfr::Parameterization parameterization =
      surfaces_.vertex.GetParameterization();
  double pixels = 0.0;
  Imath::V3d previous(0.0);
  // kEdgeSamples + 1 points from one end of the edge to the other, equally
  // spaced in the edge's parameter.
  for (int sample = 0; sample <= kEdgeSamples; ++sample) {
    Uv parameter{};
    parameterization.GetEdgeCoord(
        edge, static_cast<float>(sample) / static_cast<float>(kEdgeSamples),
        parameter.data());
    surfaces_.vertex_stencil.At(surfaces_.vertex, parameter);
    const Imath::V3d world = device::TransformPoint(
        dicing.viewpoint.object_to_world,
        Imath::V3d(
            surfaces_.vertex_stencil.Position(surface_->cage.points).value));
    if (sample > 0) {
      pixels +=
          PixelLength(dicing.scale, dicing.viewpoint.eye, previous, world);
    }
    previous = world;
  }
  return pixels;
}

void Refiner::RateFaceEdges(Index face) {
  if (!factory_.InitVertexSurface(face, &surfaces_.vertex)) {
    return;
  }
  surfaces_.vertex_stencil.Bind(surfaces_.vertex);
  const double target = Target(surfaces_.vertex);
  const ConstIndexArray edges = base_->GetFaceEdges(face);
  int edge = 0;
  // Far's face edges are in the order of the face's vertices, as the
  // parameterization's edges are, so `edge` and `index` name the same one.
  for (const Index index : edges) {
    std::uint32_t& rate = edge_rates_.at(static_cast<std::size_t>(index));
    rate = std::max(rate, EdgeRate(EdgePixels(edge), target));
    ++edge;
  }
}

void Refiner::RateEdges() {
  for (Index face = 0; face < base_->GetNumFaces(); ++face) {
    // Holes, and boundary faces under kNone, have no surface to measure.
    if (factory_.FaceHasLimitSurface(face)) {
      RateFaceEdges(face);
    }
  }
}

void Refiner::Reset() {
  // One array of points per motion sample, or one at the frame.
  const std::size_t samples =
      std::max<std::size_t>(surface_->cage.point_motion.size(), 1);
  out_ = {};
  out_.points.resize(samples);
  out_.point_values.resize(surface_->point_values.size());
  out_.face_varying.resize(surface_->face_varying.size());
  vertex_points_.assign(static_cast<std::size_t>(base_->GetNumVertices()),
                        kNoPoint);
  edge_points_.assign(static_cast<std::size_t>(base_->GetNumEdges()), {});
  frame_.clear();
  world_.clear();
  face_longest_.assign(static_cast<std::size_t>(base_->GetNumFaces()), 0.0);
}

void Refiner::Tessellate() {
  Reset();
  for (Index face = 0; face < base_->GetNumFaces(); ++face) {
    if (factory_.FaceHasLimitSurface(face)) {
      TessellateFace(face);
    }
  }
  // The longest edge of all faces: what the caller reports against the rate.
  out_.longest_edge = std::ranges::fold_left(
      face_longest_, 0.0,
      [](double longest, double length) { return std::max(longest, length); });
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

std::uint32_t Refiner::NewPoint(std::size_t coord,
                                FaceTessellation& tessellation) {
  const auto point =
      static_cast<std::uint32_t>(frame_.size() + tessellation.made.size());
  tessellation.made.push_back(coord);
  return point;
}

void Refiner::AssignEdgePoints(Index edge, Index from, std::size_t count,
                               FaceTessellation& tessellation) {
  EdgePoints& shared = edge_points_.at(static_cast<std::size_t>(edge));
  const std::size_t coord = tessellation.points.size();
  // The first face along the edge makes its points, consecutively.
  if (shared.first == kNoPoint) {
    shared.first =
        static_cast<std::uint32_t>(frame_.size() + tessellation.made.size());
    shared.from = from;
    for (std::size_t along = 0; along < count; ++along) {
      tessellation.points.push_back(NewPoint(coord + along, tessellation));
    }
    return;
  }
  // A face on the other side of the edge walks it the other way.
  const bool reversed = shared.from != from;
  for (std::size_t along = 0; along < count; ++along) {
    const std::size_t offset = reversed ? count - 1 - along : along;
    tessellation.points.push_back(shared.first +
                                  static_cast<std::uint32_t>(offset));
  }
}

void Refiner::AssignPoints(Index face, const bfr::Tessellation& pattern,
                           FaceTessellation& tessellation) {
  const ConstIndexArray vertices = base_->GetFaceVertices(face);
  const ConstIndexArray edges = base_->GetFaceEdges(face);
  tessellation.points.clear();
  tessellation.made.clear();
  // Bfr's boundary coordinates go corner, then that corner's edge's inner
  // points, around the face: edge i runs from vertex i to vertex i + 1.
  int corner = 0;
  for (const auto [vertex, edge] : std::views::zip(vertices, edges)) {
    std::uint32_t& shared = vertex_points_.at(static_cast<std::size_t>(vertex));
    if (shared == kNoPoint) {
      shared = NewPoint(tessellation.points.size(), tessellation);
    }
    tessellation.points.push_back(shared);
    AssignEdgePoints(edge, vertex,
                     static_cast<std::size_t>(pattern.GetNumEdgeCoords(corner)),
                     tessellation);
    ++corner;
  }
  // The interior coordinates are this face's alone.
  const auto coords = static_cast<std::size_t>(pattern.GetNumCoords());
  for (std::size_t coord = tessellation.points.size(); coord < coords;
       ++coord) {
    tessellation.points.push_back(NewPoint(coord, tessellation));
  }
}

// A face-varying surface that fails to build on this face is left invalid,
// and EvaluateCorner gives its corners zeros.
void Refiner::InitSurfaces(Index face) {
  surfaces_.vertex_stencil.Bind(surfaces_.vertex);
  if (varying_ == Varying::kPresent &&
      factory_.InitVaryingSurface(face, &surfaces_.varying)) {
    surfaces_.varying_stencil.Bind(surfaces_.varying);
  }
  for (std::size_t channel = 0; channel < surfaces_.face_varying.size();
       ++channel) {
    FaceSurface& surface = surfaces_.face_varying.at(channel);
    if (factory_.InitFaceVaryingSurface(
            face, &surface, static_cast<SurfaceFactory::FVarID>(channel))) {
      surfaces_.face_varying_stencils.at(channel).Bind(surface);
    }
  }
}

void Refiner::EvaluatePoint(std::uint32_t point, const Uv& parameter) {
  if (surfaces_.varying.IsValid()) {
    surfaces_.varying_stencil.At(surfaces_.varying, parameter);
  }
  const Cage& cage = surface_->cage;
  const Stencil& stencil = surfaces_.vertex_stencil;
  const device::Float3 frame = stencil.Position(cage.points);
  frame_.at(point) = frame;
  world_.at(point) = device::TransformPoint(
      surface_->dicing.viewpoint.object_to_world, Imath::V3d(frame.value));
  // The stencil depends only on (u, v), not on where the cage's points are,
  // so one evaluation places the point at every motion sample.
  if (cage.point_motion.empty()) {
    out_.points.front().at(point) = frame;
  }
  for (std::size_t sample = 0; sample < cage.point_motion.size(); ++sample) {
    out_.points.at(sample).at(point) =
        stencil.Position(ElementOf(cage.point_motion, sample));
  }
  for (std::size_t index = 0; index < surface_->point_values.size(); ++index) {
    const PointValues& values = ElementOf(surface_->point_values, index);
    // Vertex primvars follow the points' limit stencil; varying ones the
    // linear one.
    const Stencil& weights = values.smoothness == Smoothness::kLinear
                                 ? surfaces_.varying_stencil
                                 : stencil;
    Append(weights.Weigh(values.values, values.components), values.components,
           out_.point_values.at(index));
  }
}

void Refiner::EvaluateCorner(const Uv& parameter) {
  // The normal is the limit surface's own, from the frame's cage, not an
  // average of the triangles': it is smooth where the surface is, and
  // differs on either side of a crease since each face evaluates its own.
  const Imath::V3f normal =
      surfaces_.vertex_stencil.Normal(surface_->cage.points);
  out_.normals.insert(out_.normals.end(), {normal.x, normal.y, normal.z});
  for (std::size_t channel = 0; channel < surfaces_.face_varying.size();
       ++channel) {
    const FaceVaryingValues& values =
        ElementOf(surface_->face_varying, channel);
    std::vector<float>& out = out_.face_varying.at(channel);
    const FaceSurface& surface = surfaces_.face_varying.at(channel);
    if (!surface.IsValid()) {
      out.resize(out.size() + values.components, 0.0F);
      continue;
    }
    Stencil& stencil = surfaces_.face_varying_stencils.at(channel);
    stencil.At(surface, parameter);
    Append(stencil.Weigh(values.values, values.components), values.components,
           out);
  }
}

void Refiner::GrowPoints(std::size_t count) {
  const std::size_t total = frame_.size() + count;
  frame_.resize(total);
  world_.resize(total, Imath::V3d(0.0));
  for (std::vector<device::Float3>& sample : out_.points) {
    sample.resize(total);
  }
}

void Refiner::Evaluate(Index face, const FaceTessellation& tessellation) {
  InitSurfaces(face);
  GrowPoints(tessellation.made.size());
  // Which coordinates are new points: only those are evaluated as points;
  // every coordinate is a corner.
  std::vector<std::uint8_t> made(tessellation.points.size(), 0);
  for (const std::size_t coord : tessellation.made) {
    made.at(coord) = 1;
  }
  for (std::size_t coord = 0; coord < tessellation.points.size(); ++coord) {
    const Uv parameter{
        tessellation.coords.at(coord * 2),
        tessellation.coords.at((coord * 2) + 1),
    };
    surfaces_.vertex_stencil.At(surfaces_.vertex, parameter);
    if (made.at(coord) != 0) {
      EvaluatePoint(tessellation.points.at(coord), parameter);
    }
    EvaluateCorner(parameter);
  }
}

void Refiner::AddTriangles(Index face, const FaceTessellation& tessellation) {
  const Dicing& dicing = surface_->dicing;
  // Evaluate appended one corner per coordinate, so this face's corners are
  // the last points.size() of them, in coordinate order.
  const auto first_corner = static_cast<std::uint32_t>(
      (out_.normals.size() / 3) - tessellation.points.size());
  double& longest = face_longest_.at(static_cast<std::size_t>(face));
  for (std::size_t facet = 0; facet + 2 < tessellation.facets.size();
       facet += 3) {
    device::Triangle triangle{};
    for (std::size_t vertex = 0; vertex < 3; ++vertex) {
      const auto coord =
          static_cast<std::size_t>(tessellation.facets.at(facet + vertex));
      triangle.at(vertex) = tessellation.points.at(coord);
      out_.corners.push_back(first_corner + static_cast<std::uint32_t>(coord));
    }
    // Measured on the evaluated points, as the dicing rate is: from the
    // closest viewpoint, at the frame.
    for (std::size_t edge = 0; edge < 3; ++edge) {
      longest = std::max(longest,
                         PixelLength(dicing.scale, dicing.viewpoint.eye,
                                     world_.at(triangle.at(edge)),
                                     world_.at(triangle.at((edge + 1) % 3))));
    }
    out_.triangles.push_back(triangle);
    out_.source_faces.push_back(static_cast<std::uint32_t>(face));
  }
}

void Refiner::TessellateFace(Index face) {
  if (!factory_.InitVertexSurface(face, &surfaces_.vertex)) {
    return;
  }
  const std::vector<int> rates = FaceRates(face, surfaces_.vertex);
  // Triangles only, which is what devices take.
  bfr::Tessellation::Options options;
  options.SetFacetSize(3);
  const bfr::Tessellation pattern(surfaces_.vertex.GetParameterization(),
                                  static_cast<int>(rates.size()), rates.data(),
                                  options);
  if (!pattern.IsValid()) {
    return;
  }
  FaceTessellation tessellation;
  tessellation.coords.resize(static_cast<std::size_t>(pattern.GetNumCoords()) *
                             2);
  static_cast<void>(pattern.GetCoords(tessellation.coords.data()));
  tessellation.facets.resize(static_cast<std::size_t>(pattern.GetNumFacets()) *
                             3);
  static_cast<void>(pattern.GetFacets(tessellation.facets.data()));
  AssignPoints(face, pattern, tessellation);
  Evaluate(face, tessellation);
  AddTriangles(face, tessellation);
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
