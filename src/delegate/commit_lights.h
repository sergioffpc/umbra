// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lights a commit gives the devices: those placed, and the PortalLights
// a dome light committed targets. A light reaches the devices as its host
// copy holds it, its emission still in UsdLux's terms (see
// src/delegate/light.h); the commit adds nothing to its physics, only its
// id, its portals' ids and the textures it reads.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "commit_textures.h"
#include "commit_warnings.h"
#include "host_copy.h"
#include "hydra.h"
#include "ledger.h"
#include "light.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "views.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The lights, those converted with an instance or more, updated whole when
// they sync, and the tallies of those that are not and of what they author
// that umbra does not take, for their warnings. A portal is committed only
// while a dome guides it, and a dome holds the ids of its portals.
class Lights {
 public:
  // Commits the lights of `prims` against what `ledger` holds, counting
  // their motion into `motion` and their textures into `textures`, and
  // recording the changes into `changes`; all outlive it.
  Lights(const SyncedPrims& prims UMBRA_LIFETIMEBOUND,
         Ledger& ledger UMBRA_LIFETIMEBOUND,
         MotionTallies& motion UMBRA_LIFETIMEBOUND,
         Textures& textures UMBRA_LIFETIMEBOUND,
         ChangeSetBuilder& changes UMBRA_LIFETIMEBOUND)
      : prims_(&prims),
        ledger_(&ledger),
        motion_(&motion),
        textures_(&textures),
        changes_(&changes) {}

  // Adds, updates or removes every light: the domes with portals last, once
  // their portals have ids.
  void CommitAll();
  // Removes the lights whose prim is gone.
  void RemoveGone(const SyncedPrims& prims);

  // "warning: usd: 2 lights have light filters, which umbra does not take
  // yet; ignored (first /World/key)", and so on.
  void Report(Warnings& warnings) const;

  // The error that stops the render: the first of the lights committed.
  [[nodiscard]] const std::optional<core::Error>& fatal() const
      UMBRA_LIFETIMEBOUND {
    return fatal_;
  }

 private:
  // Adds, updates or removes `light`.
  void Commit(const pxr::SdfPath& path, LightPrim& light);
  // Gives the devices no more the light `held`.
  void Release(const HeldLight& held);
  // Counts `light` in the tallies it belongs to, and its fatal error.
  void Count(const pxr::SdfPath& path, const LightPrim& light);
  // Gives the dome `light` the ids of its portals that are committed, and
  // tallies it when it targets a prim that is not a PortalLight.
  void AssignPortals(const pxr::SdfPath& path, LightPrim& light);
  // Whether `light` is committed: converted, with an instance or more,
  // and guided by a dome if it is a portal.
  [[nodiscard]] bool IsCommitted(const pxr::SdfPath& path,
                                 const LightPrim& light) const {
    return light.IsPlaced() &&
           (!light.IsPortal() || prims_->guided_portals.contains(path));
  }

  // The prims synced, not owned.
  const SyncedPrims* prims_;
  // What the devices hold, by path, with each light's id and textures.
  Ledger* ledger_;
  // Where each committed light's motion outcome is counted.
  MotionTallies* motion_;
  // The textures the devices hold, which the lights read.
  Textures* textures_;
  // The change set the commit builds.
  ChangeSetBuilder* changes_;
  // The lights that changed, by what they author that umbra does not take.
  std::map<LightIssue, Tally> issues_;
  // The lights of each UsdLux type umbra does not take ("PluginLight").
  std::map<std::string, Tally> unsupported_;
  // The portals no dome guides.
  Tally unguided_;
  // The domes that target a prim that is not a PortalLight as a portal,
  // with the first such target.
  Tally not_portals_;
  // See fatal().
  std::optional<core::Error> fatal_;
};

// What the devices leave out of the light of `light`, as LightIssue says: that
// they sample it at all, the texture of a rect, the directions of its IES
// profile. A portal emits nothing, so it leaves nothing out.
[[nodiscard]] std::vector<LightNote> NotesOfSampling(const host::Light& light);

// "warning: usd: 3 lights link geometry, which umbra does not: every light
// lights everything (first /World/rim)": of the lights that synced since the
// last commit. Linking is decided
// (docs/adr/0041-lights-link-and-prims-choose-their-rays.md) and not built
// yet.
void ReportLightLinking(const SyncedPrims& prims, Warnings& warnings);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
