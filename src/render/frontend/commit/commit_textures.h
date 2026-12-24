// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The textures that a commit gives the devices: those that the materials and
// the lights read, each once.
//
// A texture is an image file whose colors cover a surface or a light. A color
// space says which colors the numbers in the file stand for
// (include/umbra/base/bridge/ocio/ocio.h). So a texture here is two names: the
// file, and the color space of its texels, the pixels of the image. The color
// space goes by its name in the OCIO config, the list of those umbra knows. Two
// readers of the same file in the same color space share one texture. The same
// file read in two color spaces is two textures.
//
// The commit reads no file, and converts no color. The devices receive the two
// names. They hold them, and read no texture either: every surface and light
// renders without its textures
// (include/umbra/render/backend/material/base_color.h,
// include/umbra/render/backend/light/emitter.h).
//
// The ledger counts the readers of each texture
// (include/umbra/render/frontend/commit/ledger.h). A texture is added with its
// first reader, and removed with its last.

#pragma once

#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The textures the materials and the lights read. A texture is added when
// its first reader reads it. It is removed when its last reader stops.
class Textures {
 public:
  // Counts readers into `held`, the ledger's table. Records each texture
  // added or removed into `changes`. Both outlive the Textures.
  Textures(HeldTextures& held UMBRA_LIFETIMEBOUND,
           ChangeSetBuilder& changes UMBRA_LIFETIMEBOUND)
      : held_(&held), changes_(&changes) {}

  // Makes `read` the textures that a material or a light reads, in place of
  // `held`. Counts one more reader of each of `read`, then one less of each
  // of `held`. The change set can then refer to `read` by their ids.
  void Swap(std::vector<scene::Texture>& held,
            std::vector<scene::Texture> read);
  // Counts one reader less of each of `textures`.
  void Unread(const std::vector<scene::Texture>& textures);

 private:
  // Counts one more reader of each of `textures`.
  void Read(const std::vector<scene::Texture>& textures);

  // The textures the devices hold, by file and color space, with their ids
  // and readers.
  HeldTextures* held_;
  // The change set the commit builds.
  ChangeSetBuilder* changes_;
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
