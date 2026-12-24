// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The geometry that a commit gives the devices. Each mesh that the scene places
// becomes a prototype, with its instances and its materials.
//
// A prototype is a mesh that a device holds once, however often the scene shows
// it. Each place where it shows is an instance.
// include/umbra/render/frontend/delegate/instancer.h explains both. A mesh that
// is shown once is a prototype with one instance.
//
// When a mesh is committed. A mesh is a prototype while two things hold: its
// sync converted it into a host copy, and it has an instance or more. A hidden
// or invalid mesh is not converted, and the devices do not hold it.
//
// Materials. A prototype has a list of materials: its own first, then one for
// each of its GeomSubsets bound to a material. A GeomSubset is a group of the
// mesh's faces, such as the soles of a shoe. Each triangle says which entry of
// the list it takes.
//
// Updates. An update carries change flags, which name what changed: the
// instances, the points, the triangles, and so on
// (include/umbra/contract/prim/change_set.h). The devices get only what the
// flags name. For example, a car that moves gives its new instances, and not
// its points. A device then rebuilds only what depends on them
// (include/umbra/device/memory/accel_update.h).

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <map>
#include <string>
#include <vector>

#include "commit_materials.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/light.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The meshes, as prototypes with their instances and their materials. It
// also tallies the meshes and rprims that are not prototypes, for their
// warnings.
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

  // Adds, updates or removes the prototype of `mesh`, at `path`. The
  // prototype is added when the mesh becomes placed. It is updated with the
  // members the sync changed while the mesh stays placed. It is removed when
  // the mesh is no longer placed. Commit tallies the mesh's warnings.
  void Commit(const pxr::SdfPath& path, delegate::MeshPrim& mesh);
  // Counts `prim`, of a type umbra does not render, when it synced.
  void Add(const delegate::UnsupportedPrim& prim);
  // Removes the prototypes whose mesh is gone. A destroyed mesh is not
  // among the synced `prims`, so Commit never sees it.
  void RemoveGone(const delegate::SyncedPrims& prims);

  // Reports the tallied warnings, such as "warning: usd: 3 meshes are
  // invalid, dropped (first /World/Car/Body: ...)".
  void Report(Warnings& warnings) const;

 private:
  // The keys of the materials of `mesh`: its own first, then those of its
  // GeomSubsets.
  [[nodiscard]] std::vector<std::string> MaterialKeys(
      const delegate::MeshPrim& mesh) const;
  // Gives the host copy of `mesh` its materials' ids, and gives `held` their
  // keys. The prototype gives up the materials it read before.
  void AssignMaterials(delegate::MeshPrim& mesh, HeldPrototype& held);
  // Removes the prototype `held` from the change set, and gives up reading
  // its materials.
  void Release(const HeldPrototype& held);
  // Updates the prototype `held` with what changed in `mesh`. It does
  // nothing when the sync changed nothing.
  void Update(HeldPrototype& held, delegate::MeshPrim& mesh);
  // Counts `mesh` in the tallies it belongs to. An invalid mesh counts as
  // invalid. A placed mesh counts its mesh light issues and its motion.
  void Count(const pxr::SdfPath& path, const delegate::MeshPrim& mesh);
  // Whether `mesh` is a prototype: converted, with one instance or more.
  [[nodiscard]] static bool IsPlaced(const delegate::MeshPrim& mesh) {
    return mesh.state() == delegate::MeshState::kConverted &&
           mesh.instance_count() > contract::prim::InstanceCount();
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
  std::map<delegate::LightIssue, Tally> emission_issues_;
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
