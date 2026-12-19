// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lights a commit gives the devices. They are the placed lights, and
// the PortalLights that a committed dome light targets.
//
// A light reaches the devices as its host copy holds it. Its emission is
// still in UsdLux's terms (include/umbra/render/frontend/delegate/light.h). The
// commit adds nothing to its physics. It adds only the light's id, its portals'
// ids and the textures it reads.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "commit_textures.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The lights of a commit. A light is committed when it is converted, with
// one instance or more. It is updated whole when it syncs. A portal is
// committed only while a dome light guides it. A dome light holds the ids
// of its portals.
//
// Lights also tallies, for their warnings, the lights that are not
// committed. It tallies what the lights author that umbra does not take,
// too.
class Lights {
 public:
  // Commits the lights of `prims` against what `ledger` holds. Counts their
  // motion into `motion` and their textures into `textures`. Records the
  // changes into `changes`. Every argument outlives the Lights.
  Lights(const delegate::SyncedPrims& prims UMBRA_LIFETIMEBOUND,
         Ledger& ledger UMBRA_LIFETIMEBOUND,
         MotionTallies& motion UMBRA_LIFETIMEBOUND,
         Textures& textures UMBRA_LIFETIMEBOUND,
         ChangeSetBuilder& changes UMBRA_LIFETIMEBOUND)
      : prims_(&prims),
        ledger_(&ledger),
        motion_(&motion),
        textures_(&textures),
        changes_(&changes) {}

  // Adds, updates or removes every light. The dome lights with portals come
  // last, once their portals have ids.
  void CommitAll();
  // Removes the lights whose prim is gone.
  void RemoveGone(const delegate::SyncedPrims& prims);

  // Reports the tallied warnings, one line for each kind, such as the
  // lights that have light filters.
  void Report(Warnings& warnings) const;

  // The error that stops the render. It is the first error of the lights
  // committed.
  [[nodiscard]] const std::optional<base::core::Error>& fatal() const
      UMBRA_LIFETIMEBOUND {
    return fatal_;
  }

 private:
  // Adds, updates or removes `light`.
  void Commit(const pxr::SdfPath& path, delegate::LightPrim& light);
  // Removes the light `held` from the devices, and gives up its textures.
  void Release(const HeldLight& held);
  // Counts `light` in the tallies it belongs to, and its fatal error.
  void Count(const pxr::SdfPath& path, const delegate::LightPrim& light);
  // Gives the dome light `light` the ids of its committed portals. Tallies
  // the dome light when it targets a prim that is not a PortalLight.
  void AssignPortals(const pxr::SdfPath& path, delegate::LightPrim& light);
  // Whether `light` is committed: converted, with one instance or more, and
  // guided by a dome light if it is a portal.
  [[nodiscard]] bool IsCommitted(const pxr::SdfPath& path,
                                 const delegate::LightPrim& light) const {
    return light.IsPlaced() &&
           (!light.IsPortal() || prims_->guided_portals.contains(path));
  }

  // The synced prims, which outlive the Lights.
  const delegate::SyncedPrims* prims_;
  // What the devices hold, by path, with each light's id and textures.
  Ledger* ledger_;
  // Where each committed light's motion outcome is counted.
  MotionTallies* motion_;
  // The textures the devices hold, which the lights read.
  Textures* textures_;
  // The change set the commit builds.
  ChangeSetBuilder* changes_;
  // The lights that changed, by what they author that umbra does not take.
  std::map<delegate::LightIssue, Tally> issues_;
  // The lights of each UsdLux type umbra does not take ("PluginLight").
  std::map<std::string, Tally> unsupported_;
  // The portals no dome guides.
  Tally unguided_;
  // The dome lights that target, as a portal, a prim that is not a
  // PortalLight. The tally keeps the first such target.
  Tally not_portals_;
  // See fatal().
  std::optional<base::core::Error> fatal_;
};

// What the devices leave out of the light that `light` emits, as LightIssue
// says. The devices may not sample the light at all. They may leave out a
// rect light's texture, or the directions of an IES profile. A portal
// emits nothing, so the devices leave nothing out.
[[nodiscard]] std::vector<delegate::LightNote> NotesOfSampling(
    const scene::Light& light);

// Warns of the lights that synced since the last commit and link
// geometry. umbra does not render light linking: every light lights
// everything. docs/adr/0041-lights-link-and-prims-choose-their-rays.md
// decides how light linking works. The warning reads:
//
//   warning: usd: 3 lights link geometry, which umbra does not: every light
//   lights everything (first /World/rim)
void ReportLightLinking(const delegate::SyncedPrims& prims, Warnings& warnings);

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
