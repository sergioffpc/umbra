// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What every device does to a prototype's acceleration structure when an
// update changes the prototype: keep it, refit it or rebuild it, and why
// (docs/adr/0013-devices-render-from-their-own-memory.md). Every device
// decides with this file, and builds, refits and logs in its own way. This
// file owns the theory of acceleration structures in umbra.
//
// Why a structure. To find what a ray meets first, a device tests the ray
// against the scene's triangles. Testing every one of n triangles costs O(n)
// per ray. A render traces billions of rays through millions of triangles.
// An acceleration structure organizes the triangles, so that a ray tests
// only the few it may meet.
//
// The BVH. umbra's devices use a bounding volume hierarchy (BVH). It is a
// tree, and each leaf holds a few triangles. Every node holds an
// axis-aligned bounding box (AABB) that encloses everything below the node.
// The box is [x₀, x₁] × [y₀, y₁] × [z₀, z₁], in the space of its triangles.
// A ray traverses the tree like this:
//
// 1. The ray tests a node's box with a slab test: three pairs of plane
//    distances.
// 2. When the ray misses the box, it cannot meet anything inside. The
//    traversal skips the whole subtree.
// 3. When the ray hits the box, it descends into the node's children,
//    nearest first.
// 4. Once the ray has a hit at distance t, it skips every box that starts
//    beyond t.
//
// The cost. Each level of a balanced tree splits a node's triangles among
// its k children. k = 2 in a binary tree, and Embree's nodes are wider. So a
// tree over n triangles has about logₖ n levels. With tight boxes, a ray
// visits about one path from the root to a leaf. Its cost grows as O(log n)
// box tests and a handful of triangle tests, rather than O(n).
//
// This is the typical cost, not a bound. Sibling boxes may overlap, and a
// ray that crosses an overlap descends into both. A poorly built tree can
// make a ray visit many nodes.
//
// The surface area heuristic. A tree's quality depends on how the builder
// splits the triangles at each node. Embree's builders choose splits by the
// surface area heuristic (SAH), the standard measure of a tree's quality.
// OptiX does not document how its builder splits.
//
// Take rays spread uniformly over directions and positions. A ray that hits
// a convex box P then also hits a convex box C inside it with probability
// SA(C) / SA(P), the ratio of their surface areas. The expected cost of a
// node with children A and B is then
//
//   cost = C_t + (SA(A) / SA(P)) · N_A · C_i + (SA(B) / SA(P)) · N_B · C_i
//
// with C_t the cost of a traversal step, C_i the cost of a triangle test,
// and N_A, N_B the triangles in each child. The builder picks the split
// that minimizes this cost. Small, tight boxes with few triangles each make
// a cheap tree.
//
// Two levels. Each device holds two levels of structures
// (docs/adr/0013-devices-render-from-their-own-memory.md):
//
// - One structure per prototype, the BLAS, built over its triangles in the
//   prototype's object space.
// - A TLAS, whose leaves are the instances. Each leaf is a prototype's
//   structure under the instance's transform.
//
// A ray that reaches an instance's leaf moves into the prototype's object
// space, and the device traces it through the prototype's structure. This
// file decides only for a prototype's structure. The device rebuilds the
// TLAS at every commit.
//
// When a prototype's points move over the shutter, the device builds its
// structure over all its motion samples. Each box bounds its triangles at
// each sample. A ray at time t uses the boxes interpolated to t.
//
// Three updates. When an update changes a prototype, its structure can
// follow in three ways:
//
// - Build, or rebuild: construct the tree anew from the triangles, with the
//   SAH choosing every split. It is the slowest, O(n log n), and makes the
//   best tree.
// - Refit: keep the tree's shape, that is which leaf holds which triangle
//   and how the nodes nest. Recompute every box bottom-up from the new
//   points, each node's box the union of its children's. It costs O(n),
//   much less than a build. It applies only when the triangles and their
//   number stay the same, so that every leaf still holds its triangles. The
//   structure must also be built to be refitted.
// - Keep: leave the structure as it is, when neither the triangles nor the
//   points changed. A material or a primvar changed, and no box depends on
//   those.
//
// The loss of a refit. A refit keeps the splits chosen for the points the
// tree was built from. As the points move away from those, triangles that
// were close and shared a node drift apart. That node's box grows to span
// both, sibling boxes overlap more, and rays visit more nodes. So every
// refit loosens the bounds, and the SAH cost of the tree only rises. umbra
// bounds that loss: after kMaxRefits refits in a row, the device rebuilds.
//
// A structure that can be refitted also traces more slowly than one built
// for tracing alone. Embree builds it at a lower quality, and OptiX builds
// it with OPTIX_BUILD_FLAG_ALLOW_UPDATE. So a device builds a prototype for
// tracing alone until its points first change. Then the device rebuilds it
// to be refitted. How a device traces a ray is in src/device/cpu/trace.h
// (CPU) and src/device/gpu/backend/pipeline.h (GPU).
//
// Sources:
//
// - J. David MacDonald and Kellogg S. Booth, "Heuristics for ray tracing
//   using space subdivision", The Visual Computer 6(3), 1990,
//   doi:10.1007/BF01911006. The surface area heuristic.
// - Ingo Wald, Solomon Boulos and Peter Shirley, "Ray Tracing Deformable
//   Scenes Using Dynamic Bounding Volume Hierarchies", ACM Transactions on
//   Graphics 26(1), 2007, doi:10.1145/1189762.1206075. Refitting a BVH to
//   deforming geometry, and the loss of quality that calls for a rebuild.

#pragma once

#include <cstddef>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::memory {

// Is the tag of the refits of an acceleration structure in a row, since it
// was last built.
struct RefitTag {
  using Rep = std::uint32_t;
};

// How many refits came in a row.
using RefitCount = base::quantity::Count<RefitTag>;

// The refits in a row after which a device rebuilds a prototype's
// acceleration structure, rather than refit it again. Every refit loosens
// the bounds. A rebuild restores a tree whose splits fit the current
// points. A constant of umbra's, not an option.
inline constexpr RefitCount kMaxRefits(8);

// How a prototype's acceleration structure was built.
enum class AccelKind : std::uint8_t {
  // For tracing alone, as static geometry is. The fastest to trace. It
  // cannot be refitted, only rebuilt.
  kStatic,
  // To be refitted when its points change, at some cost in tracing. Embree
  // builds it at a lower quality, and OptiX with
  // OPTIX_BUILD_FLAG_ALLOW_UPDATE.
  kRefittable,
};

// The points an acceleration structure is built or refitted from: the
// number of motion samples of a prototype's points, and of points in each.
// A refit needs both unchanged. Its tree bounds each triangle at each
// motion sample by the indices of the triangle's points.
struct AccelPoints {
  // The number of motion samples, equally spaced over the shutter. 1 for a
  // prototype that does not move, 0 for one with no points.
  base::quantity::MotionSampleCount motion_samples;
  // The number of points in each motion sample.
  contract::prim::PointCount count;

  friend bool operator==(const AccelPoints&, const AccelPoints&) = default;
};

// The points of `prototype`: its motion samples, and the points of the
// first sample, which every other sample matches. Zero of both when the
// prototype has no points.
[[nodiscard]] AccelPoints AccelPointsOf(
    const contract::prim::Prototype& prototype);

// What PlanAccelUpdate needs to know of a prototype's acceleration
// structure, as a device last built or refitted it. It is not the structure
// itself, which each device keeps in its own form.
struct HeldAccel {
  // Whether the structure can be refitted.
  AccelKind kind = AccelKind::kStatic;
  // The points the structure was built or last refitted from.
  AccelPoints points;
  // The refits in a row since the last build: 0 right after a build. The
  // looseness of the boxes grows with this count.
  RefitCount refits;
};

// What a device does to a prototype's acceleration structure at an update.
// For a rebuild, it also says why the device does not refit.
enum class AccelUpdate : std::uint8_t {
  // Keeps the structure: neither the topology nor the points changed.
  kKeep,
  // Refits the structure to the new points.
  kRefit,
  // Rebuilds the structure: the topology changed.
  kRebuildTopology,
  // Rebuilds the structure to be refitted: the points changed, and the
  // structure was built for tracing alone.
  kRebuildToRefit,
  // Rebuilds the structure: the number of motion samples, or of points,
  // changed. A refit cannot follow that.
  kRebuildPoints,
  // Rebuilds the structure: it was refitted kMaxRefits times in a row.
  kRebuildAfterRefits,
};

// What a device does to `held` at an update with `changes`. After the
// update, the prototype has `points`. The first reason that applies wins,
// in the order of AccelUpdate:
//
// - A topology change rebuilds, whatever else changed.
// - An update that changes neither the topology nor the points keeps the
//   structure.
//
// A device refits only when this returns kRefit. It counts that refit into
// HeldAccel::refits. Every rebuild resets the count.
[[nodiscard]] AccelUpdate PlanAccelUpdate(const HeldAccel& held,
                                          contract::prim::ChangeFlags changes,
                                          const AccelPoints& points);

}  // namespace umbra::device::memory

UMBRA_ASSUME_NONNULL_END
