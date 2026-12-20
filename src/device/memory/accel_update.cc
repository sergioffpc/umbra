// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The decision every device makes, at an update of a prototype, to keep,
// refit or rebuild its acceleration structure. A refit recomputes the boxes
// of a BVH over the tree it has. A rebuild makes a new tree. See
// include/umbra/device/memory/accel_update.h.
//
// PlanAccelUpdate checks these cases in order, and returns at the first
// that holds:
//
// 1. The topology changed. The triangles are new, so no leaf of the old
//    tree is valid. Rebuild.
// 2. The points did not change either. No box moves. Keep.
// 3. The structure was built for tracing alone, and cannot be refitted.
//    Its points now change, so rebuild it to be refitted.
// 4. The number of motion samples or of points changed. The tree's leaves
//    index points the prototype no longer has. Rebuild.
// 5. The structure was refitted kMaxRefits times in a row. Its boxes have
//    loosened enough. Rebuild.
// 6. Otherwise, refit.

#include "umbra/device/memory/accel_update.h"

#include <cstdint>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::memory {

AccelPoints AccelPointsOf(const contract::prim::Prototype& prototype) {
  // Every motion sample has as many points as the first
  // (include/umbra/contract/prim/prototype.h).
  return {
      .motion_samples = base::quantity::MotionSampleCount(
          static_cast<std::uint32_t>(prototype.points.size())),
      .count = contract::prim::PointCount(static_cast<std::uint32_t>(
          prototype.points.empty() ? 0 : prototype.points.front().size())),
  };
}

AccelUpdate PlanAccelUpdate(const HeldAccel& held,
                            contract::prim::ChangeFlags changes,
                            const AccelPoints& points) {
  // The topology comes before the points. New triangles come with new
  // points too, and no refit can follow them.
  if (contract::prim::HasAny(changes, contract::prim::ChangeFlags::kTopology)) {
    return AccelUpdate::kRebuildTopology;
  }
  if (!contract::prim::HasAny(changes, contract::prim::ChangeFlags::kPoints)) {
    return AccelUpdate::kKeep;
  }
  if (held.kind == AccelKind::kStatic) {
    return AccelUpdate::kRebuildToRefit;
  }
  // A refit maps each leaf's point indices to new positions, at each
  // motion sample. So it needs the same samples, and the same points in
  // each.
  if (held.points != points) {
    return AccelUpdate::kRebuildPoints;
  }
  // Each refit loosened the boxes further. A rebuild makes them tight.
  if (held.refits >= kMaxRefits) {
    return AccelUpdate::kRebuildAfterRefits;
  }
  return AccelUpdate::kRefit;
}

}  // namespace umbra::device::memory
