// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The commit: what runs once Hydra has synced the prims into their host
// copies (docs/adr/0013-devices-render-from-their-own-memory.md). It gives
// two things:
//
// - the render settings of the render, which stay on the host;
// - the change set that every device receives. It lists the cameras,
//   materials, prototypes, lights and textures added, updated and removed
//   since the last commit.
//
// Hydra syncs the prims in parallel, each into its host copy. Then Hydra
// calls the render delegate's CommitResources once, which runs the commit
// (include/umbra/render/frontend/delegate/hydra.h). The commit reads only host
// copies. It compares them with what the ledger says the devices hold
// (include/umbra/render/frontend/commit/ledger.h). It builds the differences as
// views of the host copies (include/umbra/render/frontend/scene/host_copy.h).
//
// Each device commits the change set as it moves to the frame. The device
// copies what it needs into its own memory. Meanwhile, the devices still on
// the frame before render from their own memory
// (include/umbra/device/pipeline/frame_render.h). Once every device has
// committed, the host copies may be freed, and the next frame synced.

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
};

// Builds the change set of what changed in the synced prims since the
// commit that `ledger` records. Every device commits that change set. The
// ledger then records this commit. Commit reads only the prims' host
// copies, which must outlive every device's commit of the change set. The
// change set is Committed::changes, which no device has committed yet. The
// frame's shutter is the one the prims were sampled over.
//
// What the change set holds:
// - Cameras: those the settings and their products see through. A camera
//   is added when they first see through it, and updated when it synced or
//   the shutter changed. It is removed when they no longer see through it.
// - Materials: every material prim, from its first sync to its
//   destruction. A material is updated when it syncs: as its network when
//   it translates, and as the fallback material otherwise.
// - Prototypes: each converted mesh with one instance or more. A prototype
//   is added when the mesh becomes one, updated with what its sync
//   converted, and removed when the mesh is no longer one.
// - A prototype's materials: its own and those of its GeomSubsets. Each is
//   the material bound. With none bound, it is the display color material
//   when the mesh has a displayColor, and the fallback material otherwise.
//   umbra's two materials are committed while a prototype reads them.
// - Lights: each converted light with one instance or more, as the meshes
//   are, and updated whole. A PortalLight is committed only while a
//   committed dome light targets it. A dome light carries the ids of its
//   portals.
// - Textures: each texture once, while a material or a light reads it.
//
// Fails with:
// - kNotFound when no RenderSettings prim is at the settings' path;
// - kInvalidArgument when the settings author an invalid umbra:dicingRate;
// - kInvalidArgument when the settings or a product have no camera, or one
//   that is not a Camera;
// - kInvalidArgument when a product has no orderedVars, or none that umbra
//   renders, or a product's file is not .exr;
// - kInvalidArgument when a material reads a texture or shader inside a
//   package, or a light reads a texture inside a package;
// - kUnavailable when a file cannot be written;
// - kInternal when the ledger's change set check finds the change set
//   inconsistent with those before it
//   (include/umbra/device/validation/change_set_check.h). The error names the
//   first inconsistency. The ledger then holds ids no device has, and the
//   render stops.
//
// Unsupported render vars are left out, with one warning. One warning each
// reports, with their count and the first:
// - the materials that do not translate;
// - the textures that do not resolve;
// - the materials that connect each terminal but the surface;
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
