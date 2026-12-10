// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the refinement of one surface holds from round to round: its edges'
// rates, each face's tessellation, each thread's workspace. How the rates
// are given: see src/delegate/subdivision.cc; how the faces are
// tessellated at them: see src/delegate/subdivision_tessellation.cc.

#pragma once

#include <oneapi/tbb/enumerable_thread_specific.h>
#include <opensubdiv/bfr/refinerSurfaceFactory.h>
#include <opensubdiv/bfr/surface.h>
#include <opensubdiv/bfr/tessellation.h>
#include <opensubdiv/far/topologyLevel.h>
#include <opensubdiv/far/topologyRefiner.h>
#include <opensubdiv/far/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "subdivision.h"
#include "subdivision_stencil.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal::subdivision {

// What builds a FaceSurface for any face of a Far topology, for vertex,
// varying or face-varying data. Not thread-safe: it caches the irregular
// patches it builds, by their topology, without a lock.
using SurfaceFactory = bfr::RefinerSurfaceFactory<>;

// No point: a vertex or an edge of the cage whose points no face has made
// yet.
constexpr std::uint32_t kNoPoint = std::numeric_limits<std::uint32_t>::max();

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

}  // namespace umbra::delegate::internal::subdivision

UMBRA_ASSUME_NONNULL_END
