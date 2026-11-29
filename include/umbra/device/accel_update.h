// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What every device does to a prototype's acceleration structure when an
// update changes the prototype: keep it, refit it or rebuild it, and why
// (docs/adr/0013-devices-render-from-their-own-memory.md). Every device
// decides with it, and builds, refits and logs in its own way. This file
// owns the theory of acceleration structures in umbra.
//
// Finding what a ray meets first means testing it against the scene's
// triangles. Testing every one of n triangles costs O(n) per ray, and a
// render traces billions of rays through millions of triangles. An
// acceleration structure organises the triangles so that a ray tests only
// the few it may meet. umbra's devices use a bounding volume hierarchy
// (BVH): a tree whose every node holds an axis-aligned bounding box (AABB,
// the box [x0, x1] × [y0, y1] × [z0, z1], in the space of the triangles it
// holds) that encloses everything below it, and whose leaves hold a few
// triangles each. A ray first tests a node's box (a slab test: three pairs
// of plane distances); when it misses the box, it cannot meet anything
// inside it, and the whole subtree is skipped. When it hits, the ray
// descends into the node's children, nearest first, and once it has a hit
// at distance t it skips every box that starts beyond t.
//
// Each level of a balanced tree splits the triangles below a node among
// its k children (k = 2 in a binary tree; Embree's nodes are wider), so a
// tree over n triangles has about log_k n levels. A ray skips every subtree
// whose box it misses, so with tight boxes it visits about one path from
// the root to a leaf: its cost grows as O(log n) box tests and a handful of
// triangle tests rather than O(n).
// This is the typical cost, not a bound: sibling boxes may overlap, a ray
// that crosses an overlap descends into both, and a poorly built tree can
// make a ray visit many nodes.
//
// How good a tree is depends on how the builder splits the triangles at
// each node. Embree's builders choose splits by the surface area heuristic
// (SAH), the standard measure of a tree's quality; OptiX does not document
// how its builder splits. For rays spread uniformly over directions and
// positions, the probability that a ray that hits a convex box P also hits
// a convex box C inside it is SA(C) / SA(P), the ratio of their surface
// areas. The expected cost of a node with
// children A and B is then
//
//   cost = C_t + (SA(A) / SA(P)) · N_A · C_i + (SA(B) / SA(P)) · N_B · C_i,
//
// with C_t the cost of a traversal step, C_i the cost of a triangle test,
// and N_A, N_B the triangles in each child; the builder picks the split
// that minimises it. Small, tight boxes with few triangles each make a
// cheap tree.
//
// Each device holds two levels
// (docs/adr/0013-devices-render-from-their-own-memory.md): one structure
// per prototype, in the prototype's object space, built over its
// triangles; and a top level whose leaves are the instances, each a
// prototype's structure under the instance's transform.
// A ray that reaches an instance's leaf is moved into the prototype's
// object space and traced through its structure. This file decides only
// for a prototype's structure; the device rebuilds the top level at every
// commit that changes an instance. When a prototype's points move over the
// shutter, its structure is built over all its motion samples: each box
// bounds its triangles at each sample, and a ray at time t uses the boxes
// interpolated to t.
//
// When an update changes a prototype, its structure can follow in three
// ways:
//
// - Build (or rebuild): construct the tree anew from the triangles, with
//   the SAH choosing every split. It is the slowest, O(n log n), and makes
//   the best tree.
// - Refit: keep the tree's shape, which leaf holds which triangle and how
//   the nodes nest, and recompute every box bottom-up from the new points,
//   each node's box the union of its children's. It costs O(n), much less
//   than a build, but only applies when the triangles and their number stay
//   the same, so that every leaf still holds the triangles it held, and the
//   structure was built to be refitted.
// - Keep: leave it as it is, when neither the triangles nor the points
//   changed (a material or a primvar changed, which no box depends on).
//
// A refit keeps the splits chosen for the points the tree was built from.
// As the points move away from them, triangles that were close and shared
// a node drift apart, so that node's box grows to span both, sibling boxes
// overlap more, and rays visit more nodes: every refit loosens the bounds,
// and the SAH cost of the tree only rises. umbra bounds that loss: after
// kMaxRefits refits in a row it rebuilds. A structure that can be refitted
// also traces more slowly than one built for tracing alone (Embree builds
// it at a lower quality, OptiX with OPTIX_BUILD_FLAG_ALLOW_UPDATE), so a
// device builds a prototype for tracing alone until its points first
// change, and rebuilds it then to be refitted. How a ray is then traced is
// in src/device/cpu/trace.h (CPU) and src/device/gpu/backend/pipeline.h
// (GPU).
//
// Sources:
// - J. David MacDonald and Kellogg S. Booth, "Heuristics for ray tracing
//   using space subdivision", The Visual Computer 6(3), 1990,
//   doi:10.1007/BF01911006; the surface area heuristic.
// - Ingo Wald, Solomon Boulos and Peter Shirley, "Ray Tracing Deformable
//   Scenes Using Dynamic Bounding Volume Hierarchies", ACM Transactions on
//   Graphics 26(1), 2007, doi:10.1145/1189762.1206075; refitting a BVH to
//   deforming geometry, and the loss of quality that calls for a rebuild.

#ifndef UMBRA_DEVICE_ACCEL_UPDATE_H_
#define UMBRA_DEVICE_ACCEL_UPDATE_H_

#include <cstddef>
#include <cstdint>

#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The refits in a row after which a device rebuilds, instead of refitting
// again, the acceleration structure of a prototype whose points change:
// every refit loosens its bounds, and a rebuild restores a tree whose
// splits fit the current points. A constant of umbra's, not an option.
inline constexpr int kMaxRefits = 8;

// How a prototype's acceleration structure was built.
enum class AccelKind : std::uint8_t {
  // For tracing alone, as static geometry is: the fastest to trace, and it
  // cannot be refitted, only rebuilt.
  kStatic,
  // To be refitted when its points change, at some cost in tracing: Embree
  // builds it at a lower quality, OptiX with OPTIX_BUILD_FLAG_ALLOW_UPDATE.
  kRefittable,
};

// The points an acceleration structure is built or refitted from: the
// motion samples of a prototype's points, and the points of each. A refit
// needs both unchanged, since its tree bounds each triangle at each motion
// sample by the indices of its points.
struct AccelPoints {
  // The number of motion samples, equally spaced over the shutter: 1 for a
  // prototype that does not move, 0 for one with no points.
  std::size_t motion_samples = 0;
  // The number of points in each motion sample.
  std::size_t count = 0;

  friend bool operator==(const AccelPoints&, const AccelPoints&) = default;
};

// The points of `prototype`: its motion samples and the points of the
// first, which every other sample matches; zero of both when it has none.
[[nodiscard]] AccelPoints AccelPointsOf(const Prototype& prototype);

// A prototype's acceleration structure, as a device last built or refitted
// it: what PlanAccelUpdate needs to know of it, not the structure itself,
// which each device keeps in its own form.
struct HeldAccel {
  // Whether it can be refitted.
  AccelKind kind = AccelKind::kStatic;
  // The points it was built or last refitted from.
  AccelPoints points;
  // The refits in a row since it was last built: 0 right after a build. The
  // looseness of its boxes grows with it.
  int refits = 0;
};

// What a device does to a prototype's acceleration structure at an update,
// and why it rebuilds it rather than refits it.
enum class AccelUpdate : std::uint8_t {
  // Keeps it: neither the topology nor the points changed.
  kKeep,
  // Refits it to the new points.
  kRefit,
  // Rebuilds it: the topology changed.
  kRebuildTopology,
  // Rebuilds it to be refitted: the points changed, and it was built for
  // tracing alone.
  kRebuildToRefit,
  // Rebuilds it: the number of motion samples, or of points, changed, which
  // a refit cannot follow.
  kRebuildPoints,
  // Rebuilds it: it was refitted kMaxRefits times in a row.
  kRebuildAfterRefits,
};

// What a device does to `held` at an update with `changes`, after which
// the prototype has `points`. The first reason that applies wins, in the
// order of AccelUpdate: a topology change rebuilds whatever else changed,
// and an update that changes neither the topology nor the points keeps the
// structure. A device refits only when it returns kRefit, and counts that
// refit into HeldAccel::refits; every rebuild resets the count.
[[nodiscard]] AccelUpdate PlanAccelUpdate(const HeldAccel& held,
                                          ChangeFlags changes,
                                          const AccelPoints& points);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_ACCEL_UPDATE_H_
