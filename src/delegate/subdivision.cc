// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Refine gives each edge of a cage its rate, round after round: from
// the edge's length on screen first, then raised where a triangle is still
// longer than the dicing rate. It refines the cage into triangles on its
// limit surface with OpenSubdiv's Far and Bfr layers. Subdivision surfaces,
// their rules and the limit surface: see src/delegate/subdivision.h; the
// dicing measure: see src/delegate/dicing.h.
//
// 1. CreateRefiner describes the cage to Far
//    (src/delegate/subdivision_topology.cc).
// 2. RateEdges gives every edge of the cage a rate, its count of segments:
//    for each face with a limit surface, it walks each edge along the limit
//    surface in kEdgeSamples steps, sums the steps' lengths in pixels from
//    the closest viewpoint, and takes ⌈pixels / target⌉. An edge shared by
//    two faces keeps the larger of their rates, so both cut it alike. The
//    faces are measured in parallel, each into rates of its own, and the
//    larger of each edge's is taken after.
// 3. Tessellate cuts each face into triangles at those rates, on its limit
//    surface (src/delegate/subdivision_tessellation.cc).
// 4. Once every point is placed, each triangle's edges are measured in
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

#include "dicing.h"
#include "subdivision_refiner.h"
#include "subdivision_stencil.h"
#include "subdivision_topology.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::delegate::internal::subdivision {
namespace {

// The segments an edge's length on screen is measured along: the limit
// curve over a cage edge bends, and its chord would underestimate it, so it
// is summed as a polyline of this many straight steps.
constexpr int kEdgeSamples = 4;

// The most tessellations of a surface: the first, and those that cut the
// faces whose triangles are still too long. Each round re-evaluates the
// whole surface, so they are few; a face still too long after them is
// left as it is.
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
  math::Pointd<math::World> previous;
  // kEdgeSamples + 1 points from one end of the edge to the other, equally
  // spaced in the edge's parameter.
  for (int sample = 0; sample <= kEdgeSamples; ++sample) {
    Uv parameter{};
    parameterization.GetEdgeCoord(
        edge, static_cast<float>(sample) / static_cast<float>(kEdgeSamples),
        parameter.data());
    workspace.vertex_stencil.At(workspace.vertex, parameter);
    const math::Pointd<math::World> world =
        dicing.viewpoint.object_to_world(math::Pointd<math::Object>(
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
