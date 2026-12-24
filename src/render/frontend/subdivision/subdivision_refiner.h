// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The Refiner cuts one surface into triangles, in rounds. A round tessellates
// the whole surface: it cuts every face into triangles on the limit surface.
// Where the triangles come out too large, the next round cuts finer. The
// Refiner holds what lasts from round to round:
//
// - the rate of each edge of the cage, which is the count of segments it is cut
//   into (include/umbra/render/frontend/subdivision/dicing.h);
// - the tessellation of each face: its counts, and where its results go;
// - the workspace of each thread, whose memory the faces reuse.
//
// src/render/frontend/subdivision/subdivision.cc finds the rates and runs the
// rounds. src/render/frontend/subdivision/subdivision_tessellation.cc
// tessellates the faces.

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

#include "subdivision_stencil.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::subdivision {

// Builds a FaceSurface for any face of a Far topology, for vertex, varying
// or face-varying data. A face where the cage is not regular needs a patch, a
// description of its limit surface that takes work to build. The factory
// keeps the patches in a cache, by their topology. It takes no lock, so it is
// not thread-safe.
using SurfaceFactory = bfr::RefinerSurfaceFactory<>;

// The mark of no point: a vertex or an edge of the cage whose points no face
// has made.
constexpr std::uint32_t kNoPoint = std::numeric_limits<std::uint32_t>::max();

// The points an edge of the cage gives the faces that meet there. The first
// face to reach the edge makes them, walking from the vertex `from`.
struct EdgePoints {
  // The first of the edge's inner points, which are consecutive. kNoPoint
  // until a face makes them.
  std::uint32_t first = kNoPoint;
  // The cage vertex the making face walks the edge from. A face that walks
  // the edge from the other end takes the points in reverse.
  Index from = -1;
};

// Whether a surface has values given per point that vary linearly. Such
// values need a varying surface on each face, besides the vertex one.
enum class Varying : std::uint8_t {
  // No linear point values. No varying surface is built.
  kAbsent,
  // At least one. Each face builds its varying surface too.
  kPresent,
};

// What a thread works on faces with: its own surface factory, a face's
// surfaces and their stencils, and its tessellation. The thread reuses them
// from face to face. Each face initializes every surface it reads anew. So
// what a workspace holds from an earlier face never reaches a later one.
//
// Each thread has a factory of its own because a factory's cache is not
// thread-safe. If all threads shared one factory behind a lock, they would
// wait for each other at every irregular face. Under Catmull-Clark, every
// triangle is one, and every face around an extraordinary point. A patch is
// built from its topology alone. So it is the same whichever factory builds
// it.
struct FaceWorkspace {
  // Starts a workspace for faces of `topology`, with `channels`
  // face-varying channels.
  FaceWorkspace(const far::TopologyRefiner& topology, std::size_t channels)
      : factory(topology, SurfaceFactory::Options()),
        face_varying(channels),
        face_varying_stencils(channels) {}

  // Builds the faces' surfaces from the topology, which outlives the
  // factory.
  SurfaceFactory factory;
  // The limit surface of the points, which vertex primvars share.
  FaceSurface vertex;
  Stencil vertex_stencil;
  // Linear over the face, for varying primvars. Invalid when there are
  // none.
  FaceSurface varying;
  Stencil varying_stencil;
  // One per face-varying channel, over that channel's own topology.
  std::vector<FaceSurface> face_varying;
  std::vector<Stencil> face_varying_stencils;
  // The face's tessellation coordinates, (u, v) as two floats each. Bfr
  // orders the face's boundary first: from its first corner, along its first
  // edge, and on around the face. The interior follows.
  std::vector<float> coords;
  // Three coordinate indices per triangle, counterclockwise in (u, v).
  std::vector<int> facets;
};

// The tessellation of one face in one round. A face is cut by a pattern: a
// list of coordinates (u, v), and of the triangles between them. This struct
// does not hold the pattern, which each face builds again when it needs it. It
// holds what the walk over all faces needs, and what it finds: the face's
// counts, the points of its boundary, and where its points, corners and
// triangles go in the Refinement.
//
// A face that is not tessellated has no coordinates. Such a face is a hole, a
// face with no limit surface, or one that Bfr gives no valid pattern.
struct FaceTessellation {
  // The point of coordinate `coord`, as an index into the Refinement's
  // points.
  [[nodiscard]] std::uint32_t PointOf(std::size_t coord) const {
    return coord < boundary.size()
               ? boundary.at(coord)
               : first_interior +
                     static_cast<std::uint32_t>(coord - boundary.size());
  }

  // How many coordinates the face's pattern has, on its boundary and in its
  // interior together. Each is one point and one corner.
  std::size_t coords = 0;
  // How many triangles the face's pattern splits it into.
  std::size_t triangles = 0;
  // The count of inner coordinates of each edge of the face, in the order of
  // its edges. Each count is the edge's rate less one.
  std::vector<int> edge_coords;
  // The point of each boundary coordinate, in Bfr's order. The order is the
  // face's first corner, the inner coordinates of its first edge, its second
  // corner, and on around the face.
  std::vector<std::uint32_t> boundary;
  // The boundary coordinates that are new points, in increasing order. Their
  // points' indices increase too.
  std::vector<std::size_t> made;
  // The point of the first interior coordinate. Every interior coordinate is
  // a new point of this face alone, and their points are consecutive.
  std::uint32_t first_interior = 0;
  // The corner of the first coordinate. The face's corners are consecutive,
  // one per coordinate.
  std::uint32_t first_corner = 0;
  // The index of the face's first triangle in the Refinement. The face's
  // triangles are consecutive.
  std::size_t first_triangle = 0;
};

// Refines one surface. It rates the cage's edges, tessellates every face,
// and cuts further while triangles are too long. Its work on each face runs
// in parallel on oneTBB's threads. Only the points' indices are given out
// serially, face by face. The Refiner holds the surface and the topology by
// pointer, and both outlive it.
class Refiner {
 public:
  // Starts every edge of `topology`'s cage at one segment. Builds varying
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
        // Each thread builds its workspace from these on its first face. The
        // topology goes by reference, not copied.
        workspaces_(std::cref(topology), surface.face_varying.size()),
        edge_rates_(static_cast<std::size_t>(base_->GetNumEdges()), 1U),
        faces_(static_cast<std::size_t>(base_->GetNumFaces())) {}

  // Measures the edges of the cage on screen and gives each its rate. Each
  // face divides the edge's length along its limit surface by the face's
  // target. An edge keeps the largest rate any face gives it.
  void RateEdges();
  // Tessellates every face at the edges' rates, from scratch. It drops the
  // output and the shared points of a previous round.
  void Tessellate();
  // Cuts further the edges of the faces whose triangles are longer than the
  // dicing rate. Returns the number of edges it cut finer.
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
  // all edges of the triangles stay within the dicing rate. It is less than
  // the dicing rate where the triangles have diagonals.
  [[nodiscard]] Pixels<double> Target(const FaceSurface& surface) const;
  // Writes into `rates` the rates the edges of `face` need for their lengths
  // on screen, one per edge in the face's order. Writes nothing when the
  // face has no vertex surface.
  void RateFaceEdges(Index face, FaceWorkspace& workspace,
                     std::span<std::uint32_t> rates) const;
  // The length in pixels of edge `edge` of `workspace`'s bound vertex
  // surface. The edge is a curve on the limit surface, taken as kEdgeSamples
  // straight steps. The closest viewpoint's transform carries them to world
  // space, and PixelLength measures each. `edge` is the edge's index within
  // the face, from 0.
  [[nodiscard]] Pixels<double> EdgePixels(FaceWorkspace& workspace,
                                          int edge) const;
  // The pattern Bfr tessellates `face` with at its edges' rates, over its
  // vertex surface `surface`. Invalid when Bfr cannot build it.
  [[nodiscard]] bfr::Tessellation Pattern(Index face,
                                          const FaceSurface& surface) const;
  // Writes into `tessellation` the counts of `face`'s pattern at its edges'
  // rates: its coordinates, triangles and inner coordinates per edge. Writes
  // none when the face is not tessellated.
  void PatternFace(Index face, FaceWorkspace& workspace,
                   FaceTessellation& tessellation) const;
  // The rates of the edges of `face`, then its inner rates, as
  // Bfr::Tessellation takes them. An inner rate says how finely the inside of
  // the face is cut. A quad has two, along u and along v. Any other face has
  // one.
  [[nodiscard]] std::vector<int> FaceRates(Index face,
                                           const FaceSurface& surface) const;
  // Gives each face its points, its first corner and its first triangle,
  // face by face. Sizes the output for them all.
  void AssignAll();
  // Gives each coordinate of `tessellation` its point. `next` is the index
  // of the next new point. On the boundary, a coordinate takes the point an
  // earlier face made at that vertex or edge, or a new one. Inside, each
  // coordinate takes a new point.
  void AssignPoints(Index face, FaceTessellation& tessellation,
                    std::uint32_t& next);
  // Gives points to the `count` inner coordinates of `edge`. The face walks
  // the edge from the cage vertex `from`. The points are those an earlier
  // face made, in the order this face walks them, or new ones from `next`.
  void AssignEdgePoints(Index edge, Index from, std::size_t count,
                        FaceTessellation& tessellation, std::uint32_t& next);
  // Fills the output with zeros for `points` points, `corners` corners and
  // `triangles` triangles. Fills frame_ too when the points move.
  void Reset(std::size_t points, std::size_t corners, std::size_t triangles);
  // One job per array of the output, and one for frame_ when the points
  // move. Each job fills its array with zeros for `points` points, `corners`
  // corners and `triangles` triangles. The arrays of points per motion
  // sample and of the primvars must exist already.
  [[nodiscard]] std::vector<std::function<void()>> Sizings(
      std::size_t points, std::size_t corners, std::size_t triangles);
  // Evaluates the points `face` made and all its corners. Writes its
  // triangles, each where AssignAll placed it.
  void EvaluateFace(Index face, FaceWorkspace& workspace,
                    const FaceTessellation& tessellation);
  // Binds the vertex stencil to the face's vertex surface, which the caller
  // initializes. Builds and binds the face's varying and face-varying
  // surfaces. All of them live in `workspace`.
  void InitSurfaces(Index face, FaceWorkspace& workspace) const;
  // Evaluates point `point` at `parameter` of the face whose workspace is
  // `workspace`. The vertex stencil is already evaluated there. The point
  // gets its position at the frame and at each motion sample, and its
  // point values.
  void EvaluatePoint(FaceWorkspace& workspace, std::uint32_t point,
                     const Uv& parameter);
  // Evaluates corner `corner` at `parameter` of the face whose workspace is
  // `workspace`. The vertex stencil is already evaluated there. The corner
  // gets its normal and its face-varying values. A channel with no surface
  // on this face gives zeros.
  void EvaluateCorner(FaceWorkspace& workspace, std::uint32_t corner,
                      const Uv& parameter);
  // Writes the triangles of `tessellation` from its pattern's `facets`, with
  // their corners and source face.
  void WriteTriangles(Index face, const FaceTessellation& tessellation,
                      std::span<const int> facets);
  // The longest edge in pixels of the triangles of `tessellation`. It is
  // measured on the evaluated points as the dicing rate is: from the
  // closest viewpoint, at the frame.
  [[nodiscard]] Pixels<double> LongestEdge(
      const FaceTessellation& tessellation) const;
  // The points at the frame, in object space. These are frame_, or the
  // Refinement's own when the points do not move.
  [[nodiscard]] std::span<const contract::prim::Float3> FramePoints() const {
    return surface_->cage.point_motion.empty()
               ? std::span<const contract::prim::Float3>(out_.points.front())
               : std::span<const contract::prim::Float3>(frame_);
  }

  // What is refined. It outlives the refiner.
  const Surface* surface_;
  // The cage's topology in Far: its faces, edges and vertices by index.
  const far::TopologyLevel* base_;
  // Whether varying surfaces are needed.
  Varying varying_;
  // The workspace of each thread that works on faces.
  tbb::enumerable_thread_specific<FaceWorkspace> workspaces_;
  // The segments of each cage edge, by Far's edge index, from 1 to
  // kMaxEdgeRate.
  std::vector<std::uint32_t> edge_rates_;
  // Each face's tessellation in the current round, by Far's face index. The
  // vectors keep their memory from round to round.
  std::vector<FaceTessellation> faces_;
  // The point made at each cage vertex, or kNoPoint.
  std::vector<std::uint32_t> vertex_points_;
  // The points made along each cage edge.
  std::vector<EdgePoints> edge_points_;
  // The positions of the points at the frame, in object space, when the
  // points move within the shutter. Triangles are measured on them. Empty
  // when the points do not move, since the Refinement's own points are then
  // the frame's.
  std::vector<contract::prim::Float3> frame_;
  // The longest triangle edge of each face.
  std::vector<Pixels<double>> face_longest_;
  // What the last Tessellate made.
  Refinement out_;
};

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
