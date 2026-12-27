// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a mesh that stands for a smooth surface becomes its host copy. The mesh
// gives a coarse cage, and
// include/umbra/render/frontend/subdivision/subdivision.h explains how the
// surface follows from it.
//
// 1. Read the cage. It is checked like any mesh made of polygons. Creases and
//    corners, the places that stay sharp, are kept when they name points that
//    exist, and holes when they name faces that exist.
// 2. Sort the primvars (include/umbra/render/frontend/delegate/mesh.h):
//    a. One value for the mesh, or one per face, needs no work. It is kept.
//    b. Values per point or per face-vertex need values at the new points
//       between. Those made of floats are refined with the surface.
//    c. The scene's normals are left out, since the smooth surface has its own.
//       So are the inputs of skinning, and integers that would need refining:
//       there is no value between two integers.
// 3. Refine the cage into triangles small enough for the instance that looks
//    largest (subdivision::Refine).
// 4. Put the result together as a host copy. The normals and the faceVarying
//    primvars have one value per corner of a triangle.

#include "subdivided_mesh.h"

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/pxOsd/subdivTags.h>
#include <pxr/imaging/pxOsd/tokens.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/proto.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/contract/prim/primvar.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/render/frontend/delegate/mesh.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/primvar.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/dicing.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

namespace umbra::render::frontend::delegate {
namespace {

using scene::HostBuffer;

// A primvar of a subdivided mesh that OpenSubdiv refines, per point or per
// face-vertex.
struct RefinedPrimvar {
  std::string name;
  // kPerVertex for vertex and varying primvars, kPerCorner for faceVarying.
  scene::PrimvarRate rate = scene::PrimvarRate::kPerVertex;
  // kLinear for varying, kSmooth for vertex. Unused per corner.
  subdivision::Smoothness smoothness = subdivision::Smoothness::kSmooth;
  contract::prim::ComponentCount components{1};
  // One element per point, with indices applied. For a faceVarying primvar,
  // the distinct values.
  HostBuffer<float> numbers;
  // kPerCorner only. The value of each face-vertex.
  std::vector<std::uint32_t> indices;
};

// The primvars of a subdivided mesh: the constant and uniform ones kept as
// they are, and those refined.
struct SubdividedPrimvars {
  // Constant and uniform primvars. They need no refining, since every
  // triangle keeps its source face.
  std::vector<scene::Primvar> kept;
  // In their order. Refine returns their values in the same order.
  std::vector<RefinedPrimvar> refined;
};

// A primvar of a subdivided mesh that OpenSubdiv refines, from its float
// values at `rate`, kPerVertex or kPerCorner. A faceVarying primvar keeps
// its indices, which become its OpenSubdiv channel. A primvar per point has
// its indices applied. Fails when the count of values does not match.
std::expected<RefinedPrimvar, std::string> Refined(Values values,
                                                   const SourcePrimvar& source,
                                                   scene::PrimvarRate rate,
                                                   const Polygons& shape,
                                                   std::size_t points) {
  RefinedPrimvar refined{
      .name = source.name.GetString(),
      .rate = rate,
      .smoothness = source.interpolation == pxr::HdInterpolationVarying
                        ? subdivision::Smoothness::kLinear
                        : subdivision::Smoothness::kSmooth,
      .components = values.components,
      .numbers = {},
      .indices = {},
  };
  if (rate == scene::PrimvarRate::kPerCorner) {
    auto indices =
        FaceVertexValues(values, source, ElementCount(shape.indices.size()));
    if (!indices.has_value()) {
      return std::unexpected(indices.error());
    }
    refined.indices = std::move(*indices);
  } else {
    auto elements =
        Elements(std::move(values), source, rate, ElementCount(points));
    if (!elements.has_value()) {
      return std::unexpected(elements.error());
    }
    values = std::move(*elements);
  }
  refined.numbers = std::get<HostBuffer<float>>(std::move(values.numbers));
  return refined;
}

// Sorts a primvar of a subdivided mesh of `points` points into `out`. The
// primvar is kept, refined, or dropped with a debug message.
std::expected<void, std::string> SortPrimvar(const SourcePrimvar& source,
                                             const Polygons& shape,
                                             std::size_t points,
                                             std::string_view path,
                                             SubdividedPrimvars& out) {
  std::optional<Classified> classified = Classify(source, path);
  if (!classified.has_value()) {
    return {};
  }
  const scene::PrimvarRate rate = classified->rate;
  Values& values = classified->values;
  if (rate == scene::PrimvarRate::kConstant ||
      rate == scene::PrimvarRate::kPerFace) {
    const ElementCount needed(rate == scene::PrimvarRate::kConstant
                                  ? 1
                                  : shape.face_vertex_counts.size());
    auto elements = Elements(std::move(values), source, rate, needed);
    if (!elements.has_value()) {
      return std::unexpected(elements.error());
    }
    out.kept.push_back({
        .name = source.name.GetString(),
        .rate = rate,
        .components = elements->components,
        .values = std::move(elements->numbers),
        .indices = {},
    });
    return {};
  }
  if (!std::holds_alternative<HostBuffer<float>>(values.numbers)) {
    UMBRA_LOG_DEBUG(kUsd, "{}: primvar {} of integers not refined; dropped",
                    path, source.name.GetString());
    return {};
  }
  auto refined = Refined(std::move(values), source, rate, shape, points);
  if (!refined.has_value()) {
    return std::unexpected(refined.error());
  }
  out.refined.push_back(std::move(*refined));
  return {};
}

// The primvars of `source`, a subdivided mesh of `points` points, except its
// points, its normals and its skinning inputs.
std::expected<SubdividedPrimvars, std::string> SortPrimvars(
    const SourceMesh& source, const Polygons& shape, std::size_t points) {
  SubdividedPrimvars sorted;
  for (const SourcePrimvar& primvar : source.primvars) {
    if (primvar.name == pxr::HdTokens->points ||
        primvar.name == pxr::HdTokens->normals || IsSkinningInput(primvar)) {
      continue;
    }
    if (auto done = SortPrimvar(primvar, shape, points, source.path, sorted);
        !done.has_value()) {
      return std::unexpected(done.error());
    }
  }
  return sorted;
}

// The scheme of a subdivisionScheme token. Any token other than loop and
// bilinear gives Catmull-Clark, USD's default.
subdivision::Scheme SchemeOf(const pxr::TfToken& scheme) {
  if (scheme == pxr::PxOsdOpenSubdivTokens->loop) {
    return subdivision::Scheme::kLoop;
  }
  if (scheme == pxr::PxOsdOpenSubdivTokens->bilinear) {
    return subdivision::Scheme::kBilinear;
  }
  return subdivision::Scheme::kCatmullClark;
}

// The boundary rule of an interpolateBoundary token. Any token other than
// none and edgeOnly gives edgeAndCorner, USD's default.
subdivision::BoundaryInterpolation BoundaryOf(const pxr::TfToken& rule) {
  if (rule == pxr::PxOsdOpenSubdivTokens->none) {
    return subdivision::BoundaryInterpolation::kNone;
  }
  if (rule == pxr::PxOsdOpenSubdivTokens->edgeOnly) {
    return subdivision::BoundaryInterpolation::kEdgeOnly;
  }
  return subdivision::BoundaryInterpolation::kEdgeAndCorner;
}

// The face-varying rule of a faceVaryingLinearInterpolation token. Any token
// not in the table gives cornersPlus1, USD's default.
subdivision::FaceVaryingInterpolation FaceVaryingOf(const pxr::TfToken& rule) {
  using subdivision::FaceVaryingInterpolation;
  const auto& tokens = *pxr::PxOsdOpenSubdivTokens;
  const std::array<std::pair<pxr::TfToken, FaceVaryingInterpolation>, 5> rules{
      {
          {tokens.none, FaceVaryingInterpolation::kNone},
          {tokens.cornersOnly, FaceVaryingInterpolation::kCornersOnly},
          {tokens.cornersPlus2, FaceVaryingInterpolation::kCornersPlus2},
          {tokens.boundaries, FaceVaryingInterpolation::kBoundaries},
          {tokens.all, FaceVaryingInterpolation::kAll},
      },
  };
  const auto* const found = std::ranges::find(
      rules, rule, &std::pair<pxr::TfToken, FaceVaryingInterpolation>::first);
  return found != rules.end() ? found->second
                              : FaceVaryingInterpolation::kCornersPlus1;
}

// The values of `array`, copied into a vector that may be indexed with
// bounds checks.
template <typename T>
std::vector<T> CopyOf(const pxr::VtArray<T>& array) {
  return {array.begin(), array.end()};
}

// Whether `point` is the index of one of `points` points.
bool IsPoint(int point, std::size_t points) {
  return std::cmp_greater_equal(point, 0) && std::cmp_less(point, points);
}

// The creases of `tags`, as the scene delegate gives them. Each crease is a
// chain of points, `lengths` of them. The chains lie end to end in
// `indices`.
struct CreaseTags {
  // The points of every crease, crease after crease.
  std::vector<int> indices;
  // The number of points of each crease. A crease of n points has n − 1
  // edges.
  std::vector<int> lengths;
  // One sharpness per crease, or one per edge of every crease in order.
  std::vector<float> weights;
};

// The sharp edges of crease number `crease` of `tags`, between points below
// `points`. The crease's points start at `first` in `tags.indices`. `made`
// sharp edges precede them.
std::vector<subdivision::Crease> CreaseEdges(const CreaseTags& tags,
                                             std::size_t crease,
                                             std::size_t first,
                                             std::size_t made,
                                             std::size_t points) {
  // USD allows a sharpness per crease or per edge. The count tells which.
  const bool per_crease = tags.weights.size() == tags.lengths.size();
  const auto length =
      static_cast<std::size_t>(std::max(tags.lengths.at(crease), 0));
  std::vector<subdivision::Crease> edges;
  for (std::size_t edge = first + 1; edge < first + length; ++edge) {
    const std::size_t weight = per_crease ? crease : made + edges.size();
    // Malformed tags lose the edge, not the mesh.
    if (edge >= tags.indices.size() || weight >= tags.weights.size() ||
        !IsPoint(tags.indices.at(edge - 1), points) ||
        !IsPoint(tags.indices.at(edge), points)) {
      continue;
    }
    edges.push_back({
        .from = contract::prim::PointIndex(
            static_cast<std::uint32_t>(tags.indices.at(edge - 1))),
        .to = contract::prim::PointIndex(
            static_cast<std::uint32_t>(tags.indices.at(edge))),
        .sharpness = tags.weights.at(weight),
    });
  }
  return edges;
}

// The sharp edges of the creases of `tags`, between points below `points`.
// Each crease is a chain of points, sharp as a whole or edge by edge.
std::vector<subdivision::Crease> CreasesOf(const pxr::PxOsdSubdivTags& tags,
                                           std::size_t points) {
  const CreaseTags crease_tags{
      .indices = CopyOf(tags.GetCreaseIndices()),
      .lengths = CopyOf(tags.GetCreaseLengths()),
      .weights = CopyOf(tags.GetCreaseWeights()),
  };
  std::vector<subdivision::Crease> creases;
  std::size_t first = 0;
  for (std::size_t crease = 0; crease < crease_tags.lengths.size(); ++crease) {
    const std::vector<subdivision::Crease> edges =
        CreaseEdges(crease_tags, crease, first, creases.size(), points);
    creases.insert(creases.end(), edges.begin(), edges.end());
    first +=
        static_cast<std::size_t>(std::max(crease_tags.lengths.at(crease), 0));
  }
  return creases;
}

// The sharp corners of `tags`, at points below `points`, each with its
// sharpness. Corners with no weight, or out of range, are ignored.
std::vector<subdivision::Corner> CornersOf(const pxr::PxOsdSubdivTags& tags,
                                           std::size_t points) {
  const std::vector<int> indices = CopyOf(tags.GetCornerIndices());
  const std::vector<float> weights = CopyOf(tags.GetCornerWeights());
  std::vector<subdivision::Corner> corners;
  for (std::size_t corner = 0;
       corner < std::min(indices.size(), weights.size()); ++corner) {
    const int point = indices.at(corner);
    if (IsPoint(point, points)) {
      corners.push_back({
          .point =
              contract::prim::PointIndex(static_cast<std::uint32_t>(point)),
          .sharpness = weights.at(corner),
      });
    }
  }
  return corners;
}

// What a cage points into, besides the source mesh. It must outlive the
// Cage and the refinement.
struct CageArrays {
  // The cage's faces, checked.
  Polygons shape;
  // The cage's holes, in range.
  std::vector<std::uint32_t> holes;
  std::vector<subdivision::Crease> creases;
  std::vector<subdivision::Corner> corners;
  // The cage's points at the frame, in meters.
  HostBuffer<scene::Float3> frame;
  // The cage's points at each motion sample, in meters. Empty when the
  // points do not move.
  std::vector<HostBuffer<scene::Float3>> motion;
  // A view of each of `motion`, as the Cage takes them.
  std::vector<std::span<const scene::Float3>> motion_spans;
};

// The control cage of `source`, from `arrays`. Its rules come from the
// mesh's topology and subdivision tags.
subdivision::Cage CageOf(const SourceMesh& source, const CageArrays& arrays) {
  const pxr::PxOsdSubdivTags& tags = source.subdiv_tags;
  return {
      .scheme = SchemeOf(source.topology.GetScheme()),
      .boundary = BoundaryOf(tags.GetVertexInterpolationRule()),
      .face_varying = FaceVaryingOf(tags.GetFaceVaryingInterpolationRule()),
      .triangles =
          tags.GetTriangleSubdivision() == pxr::PxOsdOpenSubdivTokens->smooth
              ? subdivision::TriangleSubdivision::kSmooth
              : subdivision::TriangleSubdivision::kCatmullClark,
      .creasing = tags.GetCreaseMethod() == pxr::PxOsdOpenSubdivTokens->chaikin
                      ? subdivision::Creasing::kChaikin
                      : subdivision::Creasing::kUniform,
      .orientation =
          source.topology.GetOrientation() == pxr::HdTokens->leftHanded
              ? subdivision::Orientation::kLeftHanded
              : subdivision::Orientation::kRightHanded,
      .face_vertex_counts = arrays.shape.face_vertex_counts,
      .face_vertex_indices = arrays.shape.indices,
      .holes = arrays.holes,
      .creases = arrays.creases,
      .corners = arrays.corners,
      .points = arrays.frame,
      .point_motion = arrays.motion_spans,
  };
}

// Reads the cage of `source` into `arrays`, with its lengths scaled by
// `meters_per_unit`. Fails as a polygon mesh's topology does.
std::expected<void, std::string> ReadCage(const SourceMesh& source,
                                          MetersPerUnit meters_per_unit,
                                          CageArrays& arrays) {
  auto frame = PointsInMeters(source.points, meters_per_unit);
  if (!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  const auto points = CountPoints(*frame);
  if (!points.has_value()) {
    return std::unexpected(points.error());
  }
  auto shape = CheckTopology(source.topology, *points);
  if (!shape.has_value()) {
    return std::unexpected(shape.error());
  }
  arrays.holes = HolesOf(source.topology.GetHoleIndices(),
                         FacesOf(shape->face_vertex_counts));
  arrays.creases = CreasesOf(source.subdiv_tags, frame->size());
  arrays.corners = CornersOf(source.subdiv_tags, frame->size());
  arrays.shape = std::move(*shape);
  arrays.frame = std::move(*frame);
  arrays.motion = MotionInMeters(source.point_motion, meters_per_unit);
  for (const HostBuffer<scene::Float3>& sample : arrays.motion) {
    arrays.motion_spans.emplace_back(sample);
  }
  return {};
}

// What `view` dices a surface for, given its points `frame` at the frame.
// The viewpoint is that of the largest-looking of `instances`, over every
// motion sample of each instance and of the camera. See
// include/umbra/render/frontend/subdivision/dicing.h.
subdivision::Dicing DicingOf(const subdivision::DicingView& view,
                             std::span<const scene::Float3> frame,
                             std::span<const scene::Instance> instances) {
  std::vector<std::span<
      const base::math::Transformd<base::math::Object, base::math::World>>>
      transforms;
  transforms.reserve(instances.size());
  for (const scene::Instance& instance : instances) {
    transforms.emplace_back(instance.to_world);
  }
  return {
      .scale = view.scale,
      .viewpoint = subdivision::LargestViewpoint(view.scale, frame, transforms,
                                                 view.eyes),
      .rate = view.rate,
  };
}

// The primvars of a refined mesh: those of `sorted`, with the refined ones
// taking their values from `refinement`. Refine returns point values and
// face-varying values each in the order they were given. So two counters
// walk them. Every faceVarying primvar shares the refinement's corner
// indices.
std::vector<scene::Primvar> RefinedPrimvars(
    SubdividedPrimvars sorted, subdivision::Refinement& refinement) {
  std::vector<scene::Primvar> primvars = std::move(sorted.kept);
  std::size_t point_values = 0;
  std::size_t face_varying = 0;
  for (RefinedPrimvar& refined : sorted.refined) {
    const bool per_corner = refined.rate == scene::PrimvarRate::kPerCorner;
    std::vector<float>& values =
        per_corner ? refinement.face_varying.at(face_varying++)
                   : refinement.point_values.at(point_values++);
    primvars.push_back({
        .name = std::move(refined.name),
        .rate = refined.rate,
        .components = refined.components,
        .values = std::move(values),
        .indices =
            per_corner ? refinement.corners : HostBuffer<std::uint32_t>(),
    });
  }
  if (umbra::proto::Enabled()) {
    primvars.push_back({
        .name = umbra::proto::kFaceUv,
        .rate = scene::PrimvarRate::kPerCorner,
        .components = contract::prim::ComponentCount(2),
        .values = std::move(refinement.face_uv),
        .indices = refinement.corners,
    });
  }
  return primvars;
}

// The host copy of `source`, refined into `refinement` from its cage
// `shape`, with its primvars `sorted`. Its normals are the limit surface's,
// per corner. They are always computed, from the points. Its
// face_vertex_counts stay the cage's, which source faces index.
ConvertedMesh Assemble(const SourceMesh& source, Polygons shape,
                       SubdividedPrimvars sorted,
                       subdivision::Refinement refinement) {
  ConvertedMesh converted{
      .mesh = {},
      .normals = NormalsSource::kComputed,
      .longest_edge = refinement.longest_edge,
      .refine = refinement.statistics,
  };
  scene::Mesh& mesh = converted.mesh;
  mesh.path = source.path;
  mesh.sidedness = source.sidedness;
  mesh.primvars = RefinedPrimvars(std::move(sorted), refinement);
  mesh.points = std::move(refinement.points);
  mesh.triangles = std::move(refinement.triangles);
  mesh.source_faces = std::move(refinement.source_faces);
  mesh.face_vertex_counts = std::move(shape.face_vertex_counts);
  mesh.normals = {
      .name = "normals",
      .rate = scene::PrimvarRate::kPerCorner,
      .components = contract::prim::ComponentCount(3),
      .values = std::move(refinement.normals),
      .indices = std::move(refinement.corners),
  };
  return converted;
}

}  // namespace

std::expected<ConvertedMesh, std::string> RefineMesh(
    const SourceMesh& source, MetersPerUnit meters_per_unit,
    const subdivision::DicingView& view,
    std::span<const scene::Instance> instances) {
  CageArrays arrays;
  if (auto read = ReadCage(source, meters_per_unit, arrays);
      !read.has_value()) {
    return std::unexpected(read.error());
  }
  auto sorted = SortPrimvars(source, arrays.shape, arrays.frame.size());
  if (!sorted.has_value()) {
    return std::unexpected(sorted.error());
  }
  // Each set keeps the order of `sorted->refined`, as RefinedPrimvars needs.
  std::vector<subdivision::PointValues> point_values;
  std::vector<subdivision::FaceVaryingValues> face_varying;
  for (const RefinedPrimvar& refined : sorted->refined) {
    if (refined.rate == scene::PrimvarRate::kPerCorner) {
      face_varying.push_back({
          .values = refined.numbers,
          .components = refined.components,
          .indices = refined.indices,
      });
    } else {
      point_values.push_back({
          .values = refined.numbers,
          .components = refined.components,
          .smoothness = refined.smoothness,
      });
    }
  }
  auto refinement = subdivision::Refine({
      .cage = CageOf(source, arrays),
      .point_values = point_values,
      .face_varying = face_varying,
      .dicing = DicingOf(view, arrays.frame, instances),
  });
  if (!refinement.has_value()) {
    return std::unexpected(std::move(refinement.error()));
  }
  return Assemble(source, std::move(arrays.shape), *std::move(sorted),
                  *std::move(refinement));
}

}  // namespace umbra::render::frontend::delegate
