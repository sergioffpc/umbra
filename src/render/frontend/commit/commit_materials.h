// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The materials that a commit gives the devices: every material of the scene,
// and two of umbra's own.
//
// A material says how a surface scatters light. It reaches the devices as a
// material network, a graph of small shading steps
// (include/umbra/render/frontend/delegate/material.h). When umbra cannot
// translate the network of a material prim, the devices get the fallback
// material in its place.
//
// Which material a mesh reads. Every surface needs one, and a mesh may name
// none. umbra has two materials for that case
// (include/umbra/render/frontend/delegate/own_materials.h). Each material has a
// key, which names it in the ledger:
//
//   what the mesh has               the key of its material
//   a material prim of the scene    the prim's path, "/World/Looks/Skin"
//   none, but a displayColor        "displayColor", the display color material
//   neither                         "fallback", the fallback material
//
// A path starts with '/', so no path is ever one of umbra's two keys.
//
// When a material goes. The ledger counts the prototypes that read each
// material (include/umbra/render/frontend/commit/ledger.h). umbra's two
// materials exist only while a prototype reads them. The material of a prim
// that is gone stays until no prototype reads it.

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

// The materials of a commit, added, updated and removed as the file's
// description says. The commit uses it in this order: CommitPrims, then Read
// and Unread as the prototypes commit, then RemoveUnread.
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
  // of each material prim that does not translate. The change set points to
  // them, and a deque never moves what it holds as it grows.
  std::deque<scene::MaterialNetwork> made_;
  // See fatal().
  std::optional<base::core::Error> fatal_;
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
