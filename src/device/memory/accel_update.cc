// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How PlanAccelUpdate decides whether a device keeps, refits or rebuilds a
// prototype's acceleration structure, the tree of boxes through which a ray
// finds the triangles it meets. A refit resizes the boxes of the tree. A
// rebuild sorts the triangles into boxes afresh. See
// include/umbra/device/memory/accel_update.h.
//
// PlanAccelUpdate checks these cases in order, and returns at the first
// that holds:
//
// 1. The topology changed: the triangles are new. The leaves of the tree hold
//    the old ones. Rebuild.
// 2. The points did not change either. No box moves. Keep.
// 3. The structure was built for tracing alone, and cannot be refitted. Its
//    points changed once, and may change again. Rebuild it to be refitted.
// 4. The number of motion samples or of points changed. The leaves may name
//    points that the prototype no longer has. Rebuild.
// 5. The structure was refitted kMaxRefits times in a row. Its boxes may have
//    become loose. Rebuild.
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
  // points too, and no refit can follow new triangles.
  if (contract::prim::HasAny(changes, contract::prim::ChangeFlags::kTopology)) {
    return AccelUpdate::kRebuildTopology;
  }
  if (!contract::prim::HasAny(changes, contract::prim::ChangeFlags::kPoints)) {
    return AccelUpdate::kKeep;
  }
  if (held.kind == AccelKind::kStatic) {
    return AccelUpdate::kRebuildToRefit;
  }
  // A refit looks up the points that each leaf names, at each motion
  // sample. So it needs as many samples as before, and as many points in
  // each.
  if (held.points != points) {
    return AccelUpdate::kRebuildPoints;
  }
  // The triangles may be far from where the tree sorted them. A rebuild
  // sorts them afresh.
  if (held.refits >= kMaxRefits) {
    return AccelUpdate::kRebuildAfterRefits;
  }
  return AccelUpdate::kRefit;
}

}  // namespace umbra::device::memory
