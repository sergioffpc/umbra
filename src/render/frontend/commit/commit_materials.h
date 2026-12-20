// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The materials a commit gives the devices. They are every material prim,
// and umbra's two materials while a prototype reads them.
//
// A material reaches the devices as its neutral material network
// (include/umbra/render/frontend/delegate/material.h). A prim whose network
// does not translate reaches the devices as the fallback material.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "commit_textures.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/material_prim.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The materials of a commit. Each material prim is committed from its
// first sync to its destruction. umbra's two materials are committed while
// a prototype reads them. A material that a prototype still reads outlives
// its prim, until no prototype reads it.
class Materials {
 public:
  // Commits the materials of `prims` against what `ledger` holds. Counts
  // their textures into `textures`, and records the changes into
  // `changes`. Every argument outlives the Materials.
  Materials(const delegate::SyncedPrims& prims UMBRA_LIFETIMEBOUND,
            Ledger& ledger UMBRA_LIFETIMEBOUND,
            ChangeSetBuilder& changes UMBRA_LIFETIMEBOUND,
            Textures& textures UMBRA_LIFETIMEBOUND)
      : prims_(&prims),
        ledger_(&ledger),
        changes_(&changes),
        textures_(&textures) {}
  Materials(const Materials&) = delete;
  Materials& operator=(const Materials&) = delete;
  Materials(Materials&&) = delete;
  Materials& operator=(Materials&&) = delete;
  ~Materials() = default;

  // Adds or updates the material prims that synced since the last commit.
  // A prim is committed as its network when it translates, and as the
  // fallback material otherwise.
  void CommitPrims();

  // The key of the material at `material`, bound to a mesh or to one of its
  // GeomSubsets. The key is the path when a material prim is there. Else it
  // is the display color material when the mesh has a displayColor, and
  // the fallback material otherwise.
  [[nodiscard]] std::string KeyOf(const pxr::SdfPath& material,
                                  delegate::DisplayColor display_color) const;

  // Counts one more prototype reading each material of `keys`, and gives
  // their ids. umbra's materials are added on their first read.
  std::vector<contract::prim::MaterialId> Read(
      const std::vector<std::string>& keys);
  // Counts one prototype less reading each material of `keys`.
  void Unread(const std::vector<std::string>& keys);

  // Removes the materials whose prim is gone, and umbra's materials, once
  // no prototype reads them.
  void RemoveUnread();

  // The id of the display color material, when it is held.
  [[nodiscard]] std::optional<contract::prim::MaterialId> DisplayColorId()
      const;

  // The error that stops the render. It is the first error of the material
  // prims committed.
  [[nodiscard]] const std::optional<base::core::Error>& fatal() const
      UMBRA_LIFETIMEBOUND {
    return fatal_;
  }

  // Reports the tallied warnings. One line each covers the materials that
  // do not translate and the textures that do not resolve. One more line
  // covers each terminal umbra does not take. For example:
  //
  //   warning: usd: 2 materials do not translate, rendered with the
  //   fallback material (first /World/Looks/Skin: ...)
  //   warning: usd: 3 textures do not resolve, rendered with their node's
  //   fallback value (first /World/Looks/Car/Albedo: ./tex/a.exr)
  void Report(Warnings& warnings) const;

 private:
  // Adds or updates the material of `key`, as `network`, and gives the
  // held material. `network` must outlive the commit.
  HeldMaterial& Commit(const std::string& key,
                       const scene::MaterialNetwork& network);
  // Adds or updates the material prim `prim`, at `path`.
  void CommitPrim(const pxr::SdfPath& path, const delegate::MaterialPrim& prim);

  // The synced prims, which outlive the Materials.
  const delegate::SyncedPrims* prims_;
  // What the devices hold, by key, with each material's id, readers and
  // textures.
  Ledger* ledger_;
  // The change set the commit builds.
  ChangeSetBuilder* changes_;
  // The textures the devices hold, which the materials read.
  Textures* textures_;
  // The networks the commit makes: umbra's two, and the fallback material
  // of each material prim that does not translate. A deque keeps them in
  // place, since the change set views them.
  std::deque<scene::MaterialNetwork> made_;
  // See fatal().
  std::optional<base::core::Error> fatal_;
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
