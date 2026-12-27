// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Refiner::Tessellate cuts every face of a cage into triangles on the limit
// surface, at the rates of the face's edges. This file owns what a watertight
// tessellation is. The rates come from
// src/render/frontend/subdivision/subdivision.cc.
//
// The problem. Each face is cut apart from the others. Two faces that meet
// share an edge, and on the limit surface that edge is a curve. Suppose that
// the upper face cuts it into two segments, and the lower face into one:
//
//               ◆                 the upper face's two segments
//          ╱         ╲
//     ╱      a crack      ╲
//   ●───────────────────────●     the lower face's one segment
//
// The two sets of triangles then leave a crack. A ray goes through it, and a
// bright dot of the background shows in the middle of the object. The same
// number of segments is not enough either. If each face computed the points for
// itself, rounding could make them differ in the last digit, and a hair-thin
// crack would stay.
//
// The solution. An edge has one rate, whatever face asks. And each point on an
// edge or at a vertex of the cage is computed once. The first face to reach it
// makes it. The other faces use that same point, by its index. With no point
// that is there twice, no crack can open. The surface is watertight.
//
// Points and corners. Faces share positions, but not everything. At a crease,
// the surface faces two ways, so each face has its own normal at the shared
// point. At a seam, each has its own texture coordinates. So umbra keeps two
// things apart. A point has a position, and faces share it. A corner has a
// normal and the face-varying values, and belongs to one face. Each triangle
// names three points and three corners.
//
// Tessellate takes these steps:
//
// 1. In parallel, each face builds its pattern. The pattern is the way a face
//    is cut in its own (u, v): a list of coordinates (u, v), and of the
//    triangles between them (Bfr::Tessellation). The face keeps only the
//    counts: its coordinates, its triangles, and the coordinates inside each of
//    its edges.
// 2. On one thread, a walk over the faces in the order of their indices numbers
//    the points. It only counts, so it is cheap:
//    a. At each vertex and edge of the cage, the first face to come makes the
//       points. A later face reuses them. Two neighbors may walk their shared
//       edge in opposite directions. The later one then takes the points in
//       reverse.
//    b. The points inside a face are its own.
//    c. The face's corners and triangles are placed after those of the face
//       before, so each face knows where to write.
// 3. In parallel, each face builds its pattern again. It evaluates the limit
//    surface at the points it made and at all of its corners, and writes its
//    triangles. No two faces write to the same place, so no lock is needed.
// 4. In parallel, each face measures its longest triangle edge on screen. This
//    waits until all points are there, since a neighbor may have made some.
//
// The same on any number of threads. The order of the faces decides which face
// makes a shared point, and so its index and on which face's surface it is
// evaluated. Which thread is faster decides nothing. So the result is the same,
// bit for bit, from run to run.

#include <oneapi/tbb/parallel_for.h>
#include <opensubdiv/bfr/parameterization.h>
#include <opensubdiv/bfr/tessellation.h>
#include <opensubdiv/far/topologyLevel.h>
#include <opensubdiv/far/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <ranges>
#include <span>
#include <vector>

#include "subdivision_refiner.h"
#include "subdivision_stencil.h"
#include "umbra/base/core/proto.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/subdivision/dicing.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

namespace umbra::render::frontend::subdivision {
namespace {

using far::ConstIndexArray;

// Fills `values` with `size` zeros. It reuses memory that a previous round
// touched, which zeroes fast. A larger array is allocated anew, at exactly
// `size`. Growing it would copy the old values only to overwrite them. It
// would also leave spare room that the Refinement would hold on to.
template <typename T>
void Zeros(std::size_t size, std::vector<T>& values) {
  if (size > values.capacity()) {
    values = std::vector<T>(size);
    return;
  }
  values.assign(size, T{});
}

// One job per array of `arrays`. Each job fills its array with zeros for
// `count` values of the primvar of `given` at the same index. Each value
// has that primvar's components.
template <typename Given>
std::vector<std::function<void()>> PrimvarSizings(
    std::span<const Given> given, std::size_t count,
    std::vector<std::vector<float>>& arrays) {
  std::vector<std::function<void()>> sizings;
  sizings.reserve(arrays.size());
  for (std::size_t index = 0; index < arrays.size(); ++index) {
    const std::size_t size = count * ElementOf(given, index).components.Value();
    sizings.emplace_back(
        [&values = arrays.at(index), size] { Zeros(size, values); });
  }
  return sizings;
}

// Copies the first `components` numbers of `value` into slot `slot` of
// `out`, `components` numbers per slot.
void Store(const Value& value, std::uint32_t components, std::size_t slot,
           std::vector<float>& out) {
  std::ranges::copy(std::span(value).first(components),
                    std::span(out).subspan(slot * components).begin());
}

}  // namespace

std::vector<int> Refiner::FaceRates(Index face,
                                    const FaceSurface& surface) const {
  const ConstIndexArray edges = base_->GetFaceEdges(face);
  std::vector<int> rates;
  rates.reserve(static_cast<std::size_t>(edges.size()) + 2);
  for (const Index edge : edges) {
    rates.push_back(
        static_cast<int>(edge_rates_.at(static_cast<std::size_t>(edge))));
  }
  // The inside of the face is cut as finely as its finest edge in that
  // direction. OpenSubdiv would take the average of the edges, and leave the
  // triangles inside longer than those at the finest edge.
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
  // Triangles only, since devices take triangles.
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
  // Bfr's boundary coordinates go around the face: a corner, then the inner
  // points of that corner's edge. Edge i runs from vertex i to vertex i + 1.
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
  // The interior coordinates are this face's alone. They follow its
  // boundary's new points.
  tessellation.first_interior = next;
  next += static_cast<std::uint32_t>(tessellation.coords -
                                     tessellation.boundary.size());
}

std::vector<std::function<void()>> Refiner::Sizings(std::size_t points,
                                                    std::size_t corners,
                                                    std::size_t triangles) {
  const Surface& surface = *surface_;
  std::vector<std::function<void()>> sizings;
  sizings.reserve(out_.points.size() + out_.point_values.size() +
                  out_.face_varying.size() + 5);
  for (std::vector<contract::prim::Float3>& sample : out_.points) {
    sizings.emplace_back([&sample, points] { Zeros(points, sample); });
  }
  sizings.emplace_back([this, triangles] { Zeros(triangles, out_.triangles); });
  sizings.emplace_back(
      [this, triangles] { Zeros(triangles, out_.source_faces); });
  sizings.emplace_back(
      [this, triangles] { Zeros(triangles * 3, out_.corners); });
  sizings.emplace_back([this, corners] { Zeros(corners * 3, out_.normals); });
  if (umbra::proto::Enabled()) {
    sizings.emplace_back([this, corners] { Zeros(corners * 2, out_.face_uv); });
  }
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
  face_longest_.assign(faces_.size(), Pixels<double>(0.0));
  // The arrays of a large surface run to gigabytes, which take a while to
  // zero. So each array is sized on a thread of its own.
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
  // another. The first face to reach a vertex or an edge of the cage makes
  // its points. So every index depends on the faces' order alone, never on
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

// A varying or face-varying surface that fails to build on this face stays
// invalid. Its values are zeros.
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

void Refiner::EvaluatePoint(FaceWorkspace& workspace, std::uint32_t point,
                            const Uv& parameter) {
  const bool varying = workspace.varying.IsValid();
  if (varying) {
    workspace.varying_stencil.At(workspace.varying, parameter);
  }
  const Cage& cage = surface_->cage;
  const Stencil& stencil = workspace.vertex_stencil;
  const contract::prim::Float3 frame = stencil.Position(cage.points);
  // The stencil depends only on (u, v), not on where the cage's points are.
  // So one evaluation places the point at every motion sample.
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
    // Vertex primvars follow the points' limit stencil. Varying primvars
    // follow the linear one, and stay zeros where the face has none.
    if (values.smoothness == Smoothness::kLinear && !varying) {
      continue;
    }
    const Stencil& weights = values.smoothness == Smoothness::kLinear
                                 ? workspace.varying_stencil
                                 : stencil;
    Store(weights.Weigh(values.values, values.components.Value()),
          values.components.Value(), point, out_.point_values.at(index));
  }
}

void Refiner::EvaluateCorner(FaceWorkspace& workspace, std::uint32_t corner,
                             const Uv& parameter) {
  // The normal is the limit surface's own, from the cage at the frame, and not
  // an average of the triangles' normals. So it is as smooth as the surface.
  // Across a crease it differs, since each face evaluates its own.
  const base::math::Vectorf<base::math::Object> normal =
      workspace.vertex_stencil.Normal(surface_->cage.points);
  if (!out_.face_uv.empty()) {
    out_.face_uv.at(static_cast<std::size_t>(corner) * 2) = parameter.at(0);
    out_.face_uv.at((static_cast<std::size_t>(corner) * 2) + 1) =
        parameter.at(1);
  }
  std::ranges::copy(std::array{normal.x(), normal.y(), normal.z()},
                    std::span(out_.normals)
                        .subspan(static_cast<std::size_t>(corner) * 3, 3)
                        .begin());
  for (std::size_t channel = 0; channel < workspace.face_varying.size();
       ++channel) {
    const FaceSurface& surface = workspace.face_varying.at(channel);
    // The values stay at the zeros Reset wrote.
    if (!surface.IsValid()) {
      continue;
    }
    const FaceVaryingValues& values =
        ElementOf(surface_->face_varying, channel);
    Stencil& stencil = workspace.face_varying_stencils.at(channel);
    stencil.At(surface, parameter);
    Store(stencil.Weigh(values.values, values.components.Value()),
          values.components.Value(), corner, out_.face_varying.at(channel));
  }
}

void Refiner::WriteTriangles(Index face, const FaceTessellation& tessellation,
                             std::span<const int> facets) {
  std::size_t triangle = tessellation.first_triangle;
  for (std::size_t facet = 0; facet + 2 < facets.size(); facet += 3) {
    contract::prim::Triangle& points = out_.triangles.at(triangle);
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
  // PatternFace already built this surface and its pattern, on whichever
  // thread took the face then. It kept only their counts. This thread builds
  // both again, alike, since the rates are unchanged.
  if (!workspace.factory.InitVertexSurface(face, &workspace.vertex)) {
    return;
  }
  InitSurfaces(face, workspace);
  const bfr::Tessellation pattern = Pattern(face, workspace.vertex);
  workspace.coords.resize(tessellation.coords * 2);
  static_cast<void>(pattern.GetCoords(workspace.coords.data()));
  workspace.facets.resize(tessellation.triangles * 3);
  static_cast<void>(pattern.GetFacets(workspace.facets.data()));
  // Only the coordinates that are new points are evaluated as points. Every
  // coordinate is a corner. `made` is increasing, so one cursor walks it
  // alongside the boundary's coordinates.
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

Pixels<double> Refiner::LongestEdge(
    const FaceTessellation& tessellation) const {
  const Dicing& dicing = surface_->dicing;
  const std::span<const contract::prim::Float3> frame = FramePoints();
  Pixels<double> longest(0.0);
  for (const contract::prim::Triangle& triangle :
       std::span(out_.triangles)
           .subspan(tessellation.first_triangle, tessellation.triangles)) {
    // The corners in world space, in meters, through the
    // viewpoint's transform.
    std::array<base::math::Pointd<base::math::World>, 3> world{};
    for (std::size_t vertex = 0; vertex < 3; ++vertex) {
      world.at(vertex) = dicing.viewpoint.object_to_world(
          base::math::Pointd<base::math::Object>(
              ElementOf(frame, triangle.at(vertex)).value));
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
  // In parallel, once every point is placed: the triangles' lengths on
  // screen. A face's shared points may be another face's to evaluate.
  tbb::parallel_for(Index{0}, base_->GetNumFaces(), [&](Index face) {
    const auto index = static_cast<std::size_t>(face);
    face_longest_.at(index) = LongestEdge(faces_.at(index));
  });
  // The longest edge of all faces. The caller reports it against the rate.
  out_.longest_edge =
      std::ranges::fold_left(face_longest_, Pixels<double>(0.0),
                             [](Pixels<double> longest, Pixels<double> length) {
                               return std::max(longest, length);
                             });
}

}  // namespace umbra::render::frontend::subdivision
