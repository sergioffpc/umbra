// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The commit: it works out what changed in the scene since the frame before,
// and gives every device that change. This file owns what a commit is, and what
// the committer is.
//
// The problem. A scene is made of prims, such as meshes, lights, materials and
// cameras. A path names each prim, such as "/World/Car/Body". Each device
// renders from a copy of the scene in its own memory
// (include/umbra/device/pipeline/device.h). From one frame to the next, a few
// prims change, and most do not. Copying the whole scene to every device for
// every frame would waste time and memory traffic on what is already there.
//
// Before the commit comes the sync. OpenUSD's Hydra finds the prims that
// changed. Each of them converts its data into its host copy, in umbra's types
// (include/umbra/render/frontend/scene/host_copy.h). Many prims sync at once,
// and none can look at another. So no prim can tell which id the material it
// names has, or whether the devices already hold it.
// include/umbra/render/frontend/delegate/hydra.h explains the sync, and why the
// commit is a step of its own.
//
// The solution. Once every prim has synced, one thread runs Commit, which sees
// all the prims together. It compares them with the ledger, the record of what
// the devices hold (include/umbra/render/frontend/commit/ledger.h):
//
//   synced prims ───┐
//   (host copies)   ├──▶ Commit ──▶ change set ──┬──▶ cpu0's own copy
//   ledger ─────────┘      │                     └──▶ cpu1's own copy
//     ▲                    │
//     └── what they hold ──┘
//
// What comes out is the change set: the prims added, updated and removed, each
// under its id (include/umbra/contract/prim/change_set.h). For example, a car
// drives past a thousand trees. The first change set adds the car and the
// trees. The second one gives only the new place of the car.
//
// Two halves. A commit has a half on the host and a half on each device:
//
// 1. Commit builds the change set, and updates the ledger to match. The
//    committer is the part of the render delegate that does this. The render
//    delegate calls it once per frame, and the session's committer calls Commit
//    (src/render/frontend/session/session.cc).
// 2. Each device commits the change set as it moves to the frame. It copies
//    what it needs into its own memory. Meanwhile, the devices still on the
//    frame before render from their own memory
//    (include/umbra/device/pipeline/frame_render.h).
//
// The change set points into the host copies, instead of copying the prims'
// data. So the host copies stay until every device has committed. Then they may
// be freed, and the next frame may sync
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// What stays on the host. Commit also gives the render settings: which image
// files the frame writes, and through which camera each one looks. The devices
// do not receive them in the change set.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/hydra.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// What a commit needs, besides the synced prims.
struct CommitInputs {
  // The RenderSettings prim the render uses.
  pxr::SdfPath settings;
  // The scene's file. It names the implicit product, which a render
  // settings prim with no products writes.
  std::string scene_path;
  // The frame's time code, or none for the default time. It fills the frame
  // number in the products' file names.
  std::optional<base::quantity::TimeCode> time_code;
  // The frame's number in the run. The devices draw the frame's samples by
  // it (contract::product::FrameParameters).
  base::quantity::FrameIndex number;
  // The path along which the devices number the image tiles of every product
  // (include/umbra/contract/product/image_tiles.h).
  contract::product::ImageTileOrder image_tile_order =
      contract::product::ImageTileOrder::kHilbert;
  // The rectangle of the image that the run renders, if it has one
  // (include/umbra/contract/product/crop.h).
  std::optional<contract::product::Crop> crop = std::nullopt;
};

// Builds the change set of what changed in the synced prims since the
// commit that `ledger` records. The ledger then records this commit. The
// change set is Committed::changes, and no device has committed it yet. It
// points into the prims' host copies, which must outlive every device's
// commit of it. The frame's shutter is the one the prims were sampled over.
//
// What the change set holds:
// - Cameras: those the settings and their products see through. A camera
//   is added when they first see through it, and updated when it synced or
//   the shutter changed. It is removed when they no longer see through it.
// - Materials: every material prim, from its first sync to its
//   destruction, or for as long as a prototype still reads it. A material is
//   updated when it syncs: as its network when it translates, and as the
//   fallback material otherwise.
// - Prototypes: each converted mesh with one instance or more. A prototype
//   is added when the mesh becomes one, updated with what its sync
//   converted, and removed when the mesh is no longer one.
// - A prototype's materials: its own and those of its GeomSubsets, which are
//   groups of its faces with a material of their own. Each is the material
//   bound. With none bound, it is the display color material when the mesh
//   has a displayColor, and the fallback material otherwise. umbra's two
//   materials are committed while a prototype reads them
//   (include/umbra/render/frontend/delegate/own_materials.h).
// - Lights: each converted light with one instance or more, as the meshes
//   are, and updated whole. A PortalLight marks an opening, such as a
//   window, for a dome light. It is committed only while a committed dome
//   light targets it. A dome light carries the ids of its portals.
// - Textures: each texture once, while a material or a light reads it.
//
// Fails with:
// - kNotFound when no RenderSettings prim is at the settings' path;
// - kInvalidArgument when the settings author an invalid umbra:dicingRate;
// - kInvalidArgument when the settings or a product have no camera, or one
//   that is not a Camera;
// - kInvalidArgument when a product's camera has a singular transform at the
//   frame, one that flattens the scene and cannot be undone;
// - kInvalidArgument when a product has no orderedVars, or none that umbra
//   renders;
// - kInvalidArgument when an umbra:samplesPerPixel is not an int above 0, or
//   a data window holds no pixel;
// - kInvalidArgument when a material reads a texture or shader inside a
//   package, or a light reads a texture inside a package. A package is one
//   file that holds others, such as a .usdz;
// - kInternal when the ledger's change set check finds the change set
//   inconsistent with those before it
//   (include/umbra/device/validation/change_set_check.h). The error names the
//   first inconsistency.
//
// A commit that fails gives no change set, but it may have changed the
// ledger. The ledger may then hold ids that no device has, so the render
// stops. Commit does not look at the products' files. The coordinator node,
// which writes them, checks them (include/umbra/contract/product/outputs.h).
//
// Unsupported render vars are left out, with one warning. One warning each
// reports, with their count and the first:
// - the materials that do not translate;
// - the textures that do not resolve;
// - the materials that connect each terminal but the surface, such as
//   "displacement";
// - the invalid meshes;
// - the rprims of each unsupported type;
// - the lights of each unsupported type;
// - the PortalLights that no dome light targets;
// - the dome lights that target, as a portal, a prim that is not a
//   PortalLight;
// - each issue of the lights and of the mesh lights (LightIssue);
// - the lights that synced and link geometry;
// - the prims whose topology changes within the shutter;
// - the prims resampled down to kMaxMotionSamples.
//
// A warning that an earlier commit logged is not logged again.
[[nodiscard]] std::expected<delegate::Committed, base::core::Error> Commit(
    const CommitInputs& inputs, delegate::SyncedPrims& prims, Ledger& ledger);

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
