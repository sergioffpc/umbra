// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Refine decides how many segments each edge of a cage is cut into, and has the
// surface cut into triangles at those rates. Limit surfaces are explained in
// include/umbra/render/frontend/subdivision/subdivision.h, and how an edge is
// measured in include/umbra/render/frontend/subdivision/dicing.h.
//
// The rates are found in rounds, because the right ones cannot be known at
// first. The length of a face's edges says how large its triangles will be on a
// flat face. If the face bulges toward the camera, the triangles in its middle
// are larger than those at its edges. So umbra cuts the surface once, measures
// the triangles, and cuts again where they are too large:
//
// 1. CreateRefiner describes the cage to OpenSubdiv
//    (src/render/frontend/subdivision/subdivision_topology.cc).
// 2. RateEdges gives every edge of the cage a first rate:
//    a. For each face with a limit surface, it walks each edge along the limit
//       surface in kEdgeSamples steps.
//    b. It adds up the steps' lengths in pixels, from the closest viewpoint.
//       The rate is that length divided by the length a segment may have,
//       rounded up (see Target).
//    c. Two faces that share an edge may find two rates, since each measures
//       for its own shape. The edge keeps the larger, and both faces use it.
// 3. Tessellate cuts each face into triangles at those rates, on its limit
//    surface (src/render/frontend/subdivision/subdivision_tessellation.cc).
//    Then it measures the longest triangle edge L of each face, in pixels.
// 4. Where L is longer than the dicing rate r, CutFurther multiplies the rates
//    of the face's edges by L / r. For example, 10 segments whose triangles
//    reach 1.5 pixels become 15 at a dicing rate of 1. Tessellate then runs
//    again. It runs at most kMaxRounds times in all.
//
// The faces are measured and cut in parallel, on oneTBB's threads
// (docs/adr/0001-onetbb-thread-pool.md). Hydra syncs the meshes in parallel
// too, on the same threads. So one large mesh takes every thread, as many small
// ones do.

#include "umbra/render/frontend/subdivision/subdivision.h"

#include <oneapi/tbb/parallel_for.h>
#include <opensubdiv/bfr/parameterization.h>
#include <opensubdiv/far/topologyLevel.h>
#include <opensubdiv/far/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numbers>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "subdivision_refiner.h"
#include "subdivision_stencil.h"
#include "subdivision_topology.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/subdivision/dicing.h"

namespace umbra::render::frontend::subdivision {
namespace {

// The number of steps along which an edge's length on screen is measured. The
// edge is a curve on the limit surface. A straight line between its ends would
// be shorter than the curve. So the length is the sum of this many straight
// steps along it.
constexpr int kEdgeSamples = 4;

// The most tessellations of a surface: the first, and those that cut finer
// the faces whose triangles are still too long. Each round evaluates the whole
// surface again, so the rounds are few. A face whose triangles are still too
// long after them stays as it is.
constexpr int kMaxRounds = 4;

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
  contract::metric::TriangleCount cage_triangles;
  for (const auto& [count, hole] :
       std::views::zip(cage.face_vertex_counts, holes)) {
    cage_triangles +=
        contract::metric::TriangleCount(hole || count < 3 ? 0U : count - 2U);
  }
  const auto [least, most] = edge_rates.empty()
                                 ? std::pair<std::uint32_t, std::uint32_t>(1, 1)
                                 : std::pair(std::ranges::min(edge_rates),
                                             std::ranges::max(edge_rates));
  return {
      .faces = contract::prim::FaceCount(
          static_cast<std::uint32_t>(cage.face_vertex_counts.size())),
      .cage_triangles = cage_triangles,
      .min_edge_rate = SegmentCount(least),
      .max_edge_rate = SegmentCount(most),
      .rounds = RoundCount(rounds),
  };
}

}  // namespace

Pixels<double> Refiner::Target(const FaceSurface& surface) const {
  // A quad is cut into cells, and each cell into two triangles along its
  // diagonal. In a square cell, the diagonal is √2 times as long as a side,
  // by Pythagoras. So the sides are held to r / √2, and the diagonal is then
  // held to r. A Loop triangle is cut into triangles, with no diagonal.
  const Pixels<double> rate = surface_->dicing.rate;
  return surface.GetParameterization().GetType() == bfr::Parameterization::TRI
             ? rate
             : rate / std::numbers::sqrt2;
}

Pixels<double> Refiner::EdgePixels(FaceWorkspace& workspace, int edge) const {
  const Dicing& dicing = surface_->dicing;
  const bfr::Parameterization parameterization =
      workspace.vertex.GetParameterization();
  Pixels<double> pixels(0.0);
  base::math::Pointd<base::math::World> previous;
  // kEdgeSamples + 1 points from one end of the edge to the other, equally
  // spaced in the edge's parameter.
  for (int sample = 0; sample <= kEdgeSamples; ++sample) {
    Uv parameter{};
    parameterization.GetEdgeCoord(
        edge, static_cast<float>(sample) / static_cast<float>(kEdgeSamples),
        parameter.data());
    workspace.vertex_stencil.At(workspace.vertex, parameter);
    const base::math::Pointd<base::math::World> world =
        dicing.viewpoint.object_to_world(base::math::Pointd<base::math::Object>(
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
  const Pixels<double> target = Target(workspace.vertex);
  // Far's face edges are in the order of the face's vertices, as the
  // parameterization's edges are. So edge i of the face is edge i of its
  // parameterization.
  int edge = 0;
  for (std::uint32_t& rate : rates) {
    rate = EdgeRate(EdgePixels(workspace, edge), target).Value();
    ++edge;
  }
}

void Refiner::RateEdges() {
  // Each face measures its own edges into its own slots, in parallel. The
  // largest of each edge's rates is then taken on one thread. `first` holds
  // the first slot of each face.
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

std::size_t Refiner::CutFurther() {
  const Pixels<double> rate = surface_->dicing.rate;
  std::size_t cut = 0;
  for (Index face = 0; face < base_->GetNumFaces(); ++face) {
    const Pixels<double> longest =
        face_longest_.at(static_cast<std::size_t>(face));
    if (longest <= rate) {
      continue;
    }
    // n segments whose triangles reach L pixels become n · L / r, rounded
    // up, which brings the triangles to about r. The edges are shared, so
    // the neighboring faces get finer too.
    for (const Index edge : base_->GetFaceEdges(face)) {
      std::uint32_t& edge_rate = edge_rates_.at(static_cast<std::size_t>(edge));
      const std::uint32_t finer =
          EdgeRate(longest * static_cast<double>(edge_rate), rate).Value();
      cut += finer > edge_rate ? 1U : 0U;
      edge_rate = std::max(edge_rate, finer);
    }
  }
  return cut;
}

std::expected<Refinement, std::string> Refine(const Surface& surface) {
  auto topology = CreateRefiner(surface);
  if (!topology.has_value()) {
    return std::unexpected(std::move(topology.error()));
  }
  Refiner refiner(surface, **topology);
  refiner.RateEdges();
  refiner.Tessellate();
  // Stop once a round cuts no edge finer. Then every face is within the
  // rate, or its edges are at kMaxEdgeRate already.
  int rounds = 1;
  for (; rounds < kMaxRounds && refiner.CutFurther() > 0; ++rounds) {
    refiner.Tessellate();
  }
  Refinement refinement = refiner.Take();
  refinement.statistics = StatisticsOf(surface.cage, refiner.edge_rates(),
                                       static_cast<std::uint32_t>(rounds));
  return refinement;
}

}  // namespace umbra::render::frontend::subdivision
