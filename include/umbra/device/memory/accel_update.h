// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device does with a prototype's acceleration structure when the
// prototype changes: keep it, refit it or rebuild it. This file owns what an
// acceleration structure is, what makes a good one, and what a refit and a
// rebuild are. Every device decides with PlanAccelUpdate, and does the work in
// its own way. A prototype is a mesh of triangles that a device holds once,
// however many times the scene places it
// (include/umbra/render/frontend/delegate/instancer.h).
//
// The problem. A ray starts at a point and runs in a direction
// (include/umbra/base/math/ray.h). A device has to find the first triangle that
// the ray meets. It could test the ray against every triangle. But a scene has
// millions of triangles, and a render traces billions of rays.
//
// The solution. The device sorts the triangles into boxes. Testing a box is
// quick, and a ray that misses the box misses every triangle in it. Boxes go
// into larger boxes, up to one box around everything:
//
//                 ┌───────────────┐
//                 │  whole mesh   │
//                 └───┬───────┬───┘
//             ┌───────┘       └───────┐
//        ┌────┴────┐             ┌────┴────┐
//        │  left   │             │  right  │
//        └──┬───┬──┘             └──┬───┬──┘
//          ▲▲▲ ▲▲▲                 ▲▲▲ ▲▲▲     triangles, in the leaves
//
// This tree is an acceleration structure. Its kind is a bounding volume
// hierarchy (BVH): "volume" stands for the boxes, and "hierarchy" for the tree.
// Each place in the tree is a node. A node holds the smallest box around all
// that lies below it. The nodes at the bottom are the leaves, and each holds a
// few triangles. The sides of a box run along the axes, so it is also called an
// axis-aligned bounding box, or AABB (include/umbra/base/math/box.h).
//
// Searching the tree. A ray starts at the top:
//
// 1. The ray tests the box of a node. When it misses the box, it skips the
//    node and everything below.
// 2. When it enters the box, it goes on to the boxes inside, the nearest first.
// 3. In a leaf, it tests the triangles. When it meets one, it remembers how far
//    away that is.
// 4. From then on it also skips each box that begins farther away than that.
//    Nothing in such a box can be the first thing met.
//
// Testing a box. A box lies between two planes along each axis. The ray is
// between the two planes of an axis for a stretch of its length. The ray is in
// the box where it is between all three pairs at once. So the test works out
// the three stretches, and looks for a part that they share. In two
// dimensions, for a ray that is between the x planes from 2 m to 5 m along its
// length, and between the y planes from 3 m to 7 m:
//
//   along the ray   0   1   2   3   4   5   6   7
//   between x               ├───────────┤
//   between y                   ├───────────────┤
//   in the box                  ├───────┤
//
// The ray is in the box from 3 m to 5 m. Had it reached the first y plane only
// at 6 m, the stretches would share nothing, and the ray would miss the box.
//
// What it saves. Take a tree in which each node halves its triangles. A
// million triangles are halved about 20 times until one is left, so the tree
// has about 20 levels. A ray that follows one way down tests the two boxes of
// each level: about 40 boxes and a few triangles, and not a million triangles.
// With twice as many triangles, the tree has one more level. In general, the
// cost grows as O(log n) for n triangles, rather than O(n). Embree, the library
// that traces rays on the CPU, puts more than two boxes in a node, so its trees
// have fewer levels.
//
// This is the usual cost, not a limit. Two boxes side by side may overlap. A
// ray that crosses the part they share goes down into both. In a badly built
// tree, a ray visits many nodes.
//
// What makes a good tree. Whoever builds the tree chooses, at each node, which
// triangles go to which box. The surface area heuristic (SAH) says how good a
// choice is. It is the standard measure of a tree, and Embree's builder chooses
// by it. OptiX, the library that traces rays on a GPU, does not document how
// its builder chooses.
//
// The measure rests on one fact. Let rays come from everywhere, in every
// direction. The larger the outside of a box, the more rays cross it. Of the
// rays that cross a box, the share that also crosses a smaller box inside it is
// the surface area of the small box divided by that of the large one.
//
// For example, a box is 8 m long, 1 m wide and 1 m high. It holds four
// triangles at each end:
//
//   ┌────────────────────────────────┐
//   │ ▲▲▲▲                      ▲▲▲▲ │
//   └────────────────────────────────┘
//
// Its surface area is 2 · (8 + 8 + 1) = 34 m². Two choices, for 100 rays that
// cross it:
//
// - One box for each end. Each is a cube of 1 m, with a surface area of 6 m².
//   6 / 34 is about 0.18, so about 18 of the rays cross each cube, and test
//   its four triangles. That makes 18 · 4 + 18 · 4 = 144 triangle tests.
// - Two boxes that each take two triangles from each end. Each box is as long
//   as the first. All 100 rays cross both, which makes 100 · 4 + 100 · 4 = 800
//   triangle tests.
//
// The first choice is better. So the cost of a choice is the cost of testing
// the boxes, plus, for each box, the share of the rays that cross it times the
// cost of testing its triangles. The builder takes the choice that costs least.
// Small boxes with few triangles each make a cheap tree. The real rays of a
// render do not come from everywhere alike, so this is an estimate.
//
// Two levels. A scene may place one chair of 10,000 triangles a thousand times.
// One tree over all of it would hold ten million triangles. So each device
// keeps trees on two levels
// (docs/adr/0013-devices-render-from-their-own-memory.md):
//
//   TLAS          the whole scene, in world space
//    ├─ instance 1 ──┐
//    ├─ instance 2 ──┼──▶ BLAS of the chair    10,000 triangles, held once
//    ├─ ...        ──┘
//    └─ instance 1001 ──▶ BLAS of the floor
//
// - The bottom-level acceleration structure (BLAS) is the tree over the
//   triangles of one prototype. It is in object space, the coordinates that
//   the mesh was modeled in (include/umbra/base/math/spaces.h). A light with a
//   shape has a BLAS too, which holds that one shape.
// - The top-level acceleration structure (TLAS) is the tree over the whole
//   scene. Each of its leaves is an instance: one placement of a BLAS, with the
//   transform that places it (include/umbra/base/math/transform.h).
//
// A ray searches the TLAS first. At each instance that it reaches, the device
// expresses the ray in the object space of the prototype, and searches the
// BLAS. src/device/cpu/trace.h (CPU) and src/device/gpu/backend/pipeline.h
// (GPU) say how. The device rebuilds the TLAS at every commit. So this file
// decides for the BLAS of a prototype only.
//
// Points that move. A camera's shutter stays open for a while, and a mesh may
// change shape meanwhile. Its points are then given at several times, the
// motion samples (include/umbra/render/frontend/delegate/motion_samples.h). The
// structure is built over all of them, with each box known at each of these
// times. A ray has a time too, and a box is where it would be at that time. For
// example, a box runs from 0 m to 1 m as the shutter opens, and from 4 m to 5 m
// as it closes. For a ray halfway through, it runs from 2 m to 3 m.
//
// Three updates. In an animation, a mesh changes from one frame to the next,
// and its structure has to follow. There are three ways:
//
// - Rebuild it: sort the triangles into boxes afresh. It is the slowest way,
//   O(n log n), and makes the best tree.
// - Refit it: leave each triangle in the leaf it is in, and only resize the
//   boxes. The leaves come first, from the new points. Then each node's box is
//   made to hold the boxes below it, up to the top. It costs O(n), much less
//   than a rebuild. The triangles, the number of points and the number of
//   motion samples must be the same as before. Otherwise the leaves would not
//   match the points.
// - Keep it: do nothing. This is right when neither the triangles nor the
//   points changed. A new material moves no box.
//
// What a refit loses. After a refit, each box still fits its own triangles. But
// the triangles were sorted for the old points. Two that were neighbors may now
// be far apart, and one box has to reach over both:
//
//   as built                          moved, and refitted
//
//   ┌─A─────┐  ┌─B─────┐              ┌─A──────────────┐
//   │ ▲   ▲ │  │ △   △ │              │ ▲  ┌─B─────────┼───┐
//   └───────┘  └───────┘              │    │ △       ▲ │ △ │
//                                     └────┼───────────┘   │
//                                          └───────────────┘
//
// The boxes grow and overlap, so rays visit more nodes. umbra says that the
// boxes are looser. The farther the points move from where they were when the
// tree was built, the looser the boxes tend to be. A device does not measure
// this. It counts refits instead, and rebuilds the structure once it has
// refitted it kMaxRefits times in a row.
//
// Two kinds of structure. A structure has to be built in a special way to be
// refitted later, and rays then take longer to search it. A mesh that never
// changes shape should not pay for that. So a device first builds every
// structure for tracing alone. When the points of a mesh first change, the
// device rebuilds its structure so that it can be refitted. For a mesh whose
// points change at every frame:
//
//   frame 1          built for tracing alone
//   frame 2          rebuilt, to be refitted
//   frames 3 to 10   refitted, 8 times
//   frame 11         rebuilt
//   frame 12         refitted, and so on
//
// Sources:
// - J. David MacDonald and Kellogg S. Booth, "Heuristics for ray tracing
//   using space subdivision", The Visual Computer 6(3), 1990,
//   doi:10.1007/BF01911006; the surface area heuristic.
// - Ingo Wald, Solomon Boulos and Peter Shirley, "Ray Tracing Deformable
//   Scenes Using Dynamic Bounding Volume Hierarchies", ACM Transactions on
//   Graphics 26(1), 2007, doi:10.1145/1189762.1206075; refitting a BVH to
//   geometry that changes shape, and the loss that calls for a rebuild.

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
// acceleration structure, rather than refit it again. The rebuild sorts the
// triangles by where they are now, so the boxes are tight again. A constant of
// umbra's, not an option.
inline constexpr RefitCount kMaxRefits(8);

// How a prototype's acceleration structure was built.
enum class AccelKind : std::uint8_t {
  // For tracing alone, as static geometry is. The fastest to trace. It
  // cannot be refitted, only rebuilt.
  kStatic,
  // To be refitted when its points change, at some cost in tracing. A CPU
  // device asks Embree for a lower build quality, and a GPU device builds it
  // with OPTIX_BUILD_FLAG_ALLOW_UPDATE.
  kRefittable,
};

// How many points an acceleration structure is built or refitted from: the
// number of motion samples, and of points in each. A refit needs both
// unchanged. The leaves name the points of a triangle by their positions
// among the mesh's points, and hold a box for each motion sample.
struct AccelPoints {
  // The number of motion samples, equally spaced over the shutter. 1 for a
  // prototype whose points do not move while the shutter is open, 0 for one
  // with no points.
  base::quantity::MotionSampleCount motion_samples;
  // The number of points in each motion sample.
  contract::prim::PointCount count;

  friend bool operator==(const AccelPoints&, const AccelPoints&) = default;
};

// Counts the points of `prototype`: its motion samples, and the points of the
// first sample. Every other sample has as many. Both counts are zero when the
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
  // The refits in a row since the last build: 0 right after a build. It
  // stands for how loose the boxes are, which no device measures.
  RefitCount refits;
};

// What a device does to a prototype's acceleration structure at an update.
// For a rebuild, it also says why the device does not refit. The topology of
// a prototype is which points each of its triangles joins.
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
  // changed, so the leaves no longer match the points.
  kRebuildPoints,
  // Rebuilds the structure: it was refitted kMaxRefits times in a row.
  kRebuildAfterRefits,
};

// Decides what a device does to `held`, the structure of a prototype, at an
// update that makes `changes`. `points` counts the prototype's points after
// the update. They matter only when the points changed. The first case that
// applies wins:
// 1. The topology changed: rebuild, whatever else changed.
// 2. The points did not change: keep.
// 3. The structure was built for tracing alone: rebuild it to be refitted.
// 4. The number of motion samples or of points changed: rebuild.
// 5. The structure was refitted kMaxRefits times in a row: rebuild.
// 6. None of these: refit.
//
// The device then counts a refit into HeldAccel::refits, and sets the count
// back to 0 at a rebuild.
[[nodiscard]] AccelUpdate PlanAccelUpdate(const HeldAccel& held,
                                          contract::prim::ChangeFlags changes,
                                          const AccelPoints& points);

}  // namespace umbra::device::memory

UMBRA_ASSUME_NONNULL_END
