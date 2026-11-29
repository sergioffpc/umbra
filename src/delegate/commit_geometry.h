// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The geometry a commit gives the devices: each mesh placed, as a prototype
// with its instances and its materials.
//
// A device holds a mesh's triangles once, as a prototype with its own
// acceleration structure, and every placement of it as an instance in the
// top level (src/delegate/instancer.h owns instancing); a mesh that is not
// instanced is a prototype with one instance. A mesh is committed only
// while it is converted and placed at least once, and an update gives the
// devices only the members its change flags name, so that a device refits
// or rebuilds only what changed (include/umbra/device/accel_update.h).

#ifndef UMBRA_DELEGATE_COMMIT_GEOMETRY_H_
#define UMBRA_DELEGATE_COMMIT_GEOMETRY_H_

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <map>
#include <string>
#include <vector>

#include "commit_materials.h"
#include "commit_warnings.h"
#include "hydra.h"
#include "ledger.h"
#include "light.h"
#include "umbra/core/safety.h"
#include "views.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The meshes, as prototypes with their instances and their materials, and
// the tallies of those that are not, for their warnings.
class Geometry {
 public:
  Geometry(Ledger& ledger UMBRA_LIFETIMEBOUND,
           MotionTallies& motion UMBRA_LIFETIMEBOUND,
           Materials& materials UMBRA_LIFETIMEBOUND,
           ChangeSetBuilder& changes UMBRA_LIFETIMEBOUND)
      : ledger_(&ledger),
        motion_(&motion),
        materials_(&materials),
        changes_(&changes) {}

  // Adds, updates or removes the prototype of `mesh`, at `path`: added when
  // it becomes placed, updated with the members its sync changed while it
  // stays placed, removed when it no longer is. Its warnings are tallied.
  void Commit(const pxr::SdfPath& path, MeshPrim& mesh);
  // Counts `prim`, of a type umbra does not render, when it synced.
  void Add(const UnsupportedPrim& prim);
  // Removes the prototypes whose mesh is gone: destroyed, so not among the
  // synced `prims` for Commit to see.
  void RemoveGone(const SyncedPrims& prims);

  // "warning: usd: 3 meshes are invalid, dropped (first /World/Car/Body:
  // ...)", and so on.
  void Report(Warnings& warnings) const;

 private:
  // The keys of the materials of `mesh`: its own first, then those of its
  // GeomSubsets.
  [[nodiscard]] std::vector<std::string> MaterialKeys(
      const MeshPrim& mesh) const;
  // Gives the host copy of `mesh` its materials' ids, and `held` their
  // keys, giving up the materials it read before.
  void AssignMaterials(MeshPrim& mesh, HeldPrototype& held);
  // Removes the prototype `held` from the change set, and gives up reading
  // its materials.
  void Release(const HeldPrototype& held);
  // Updates the prototype `held` with what changed in `mesh`; nothing when
  // its sync changed nothing.
  void Update(HeldPrototype& held, MeshPrim& mesh);
  // Counts `mesh` in the tallies it belongs to: invalid, or, when placed,
  // its mesh light issues and its motion.
  void Count(const pxr::SdfPath& path, const MeshPrim& mesh);
  // Whether `mesh` is a prototype: converted, with an instance or more.
  [[nodiscard]] static bool IsPlaced(const MeshPrim& mesh) {
    return mesh.state() == MeshState::kConverted && mesh.instance_count() > 0;
  }

  // The ledger, whose held prototypes this updates.
  Ledger* ledger_;
  // Where each placed mesh reports what resampling did with its motion.
  MotionTallies* motion_;
  // The materials, which give a mesh's material keys their ids.
  Materials* materials_;
  // The change set the prototypes are added to, updated in and removed
  // from.
  ChangeSetBuilder* changes_;
  // The meshes that did not convert, with the reason of the first.
  Tally invalid_;
  // The rprims of each type umbra does not render, by type.
  std::map<pxr::TfToken, Tally> unsupported_;
  // The issues of the mesh lights whose emission changed.
  std::map<LightIssue, Tally> emission_issues_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_COMMIT_GEOMETRY_H_
