// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The textures a commit gives the devices. They are the textures the
// materials and the lights read, each once.
//
// A texture is a file and the color space of its texels, by its name in the
// OCIO config. The devices receive the color space with the file. They
// convert texels to ACEScg only when they read them
// (include/umbra/ext/ocio/ocio.h). Two readers of the same file in the same
// color space share one texture.

#pragma once

#include <vector>

#include "host_copy.h"
#include "ledger.h"
#include "umbra/core/safety.h"
#include "views.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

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
  void Swap(std::vector<host::Texture>& held, std::vector<host::Texture> read);
  // Counts one reader less of each of `textures`.
  void Unread(const std::vector<host::Texture>& textures);

 private:
  // Counts one more reader of each of `textures`.
  void Read(const std::vector<host::Texture>& textures);

  // The textures the devices hold, by file and color space, with their ids
  // and readers.
  HeldTextures* held_;
  // The change set the commit builds.
  ChangeSetBuilder* changes_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
