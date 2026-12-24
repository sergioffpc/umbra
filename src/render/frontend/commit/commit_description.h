// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The description of a commit: one line of the debug log that says what the
// commit gave the devices. It counts what the commit added, and how many prims
// it updated and removed. A developer reads there how much each frame changed.
//
// The description reads only the change set, which every device receives
// (include/umbra/contract/prim/change_set.h). So it describes exactly what the
// devices were given. It walks every prim added, so the commit makes it only
// when the debug log is on.

#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// What the description needs of a commit, besides the change set.
struct Description {
  // The path of the camera the settings see through.
  std::string_view camera;
  // The textures held. The change set names a material's textures by id.
  // The description looks each id up here, to count the textures by file.
  const HeldTextures* textures;
  // The id of the display color material, when it is held.
  std::optional<contract::prim::MaterialId> display_color;
};

// Describes what the commit of `settings` and `changes` added, and the
// frame's shutter `shutter`. Then it says how many prims the commit updated
// and removed. The line reads as below, wrapped here:
//
//   settings /Render/main, camera /World/cam, 1 product:
//   render/beauty.0012.exr [color, depth], 1.24M triangles in 3.4k meshes,
//   18 primvars, 2.1M instances of 3.4k prototypes, 57 materials
//   (MaterialX 40, UsdPreviewSurface 15, OSL 2), 210 textures, 300 meshes
//   on displayColor, 14 lights (rect 8, sphere 4, distant 1, dome 1),
//   shutter -0.25..0.25, 1.2k moving (max 4 samples), 2 prims updated,
//   0 removed
[[nodiscard]] std::string Describe(const delegate::RenderSettings& settings,
                                   const contract::prim::ChangeSet& changes,
                                   const contract::product::Shutter& shutter,
                                   const Description& description);

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
