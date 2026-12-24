// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the readers of the textures are counted, and when a texture is added and
// removed. src/render/frontend/commit/commit_textures.h says what a texture is.
//
// When a material or a light changes the textures it reads:
//
// 1. Count one more reader of each texture it now reads. Add to the change set
//    each texture that no one read before.
// 2. Count one reader less of each texture it read before. Remove each texture
//    that no one reads any more.
//
// The order matters for a texture that is in both lists. Say a material is the
// only reader of wood.exr, and still reads it after the change. Its count goes
// from 1 to 2, and back to 1. The other way round, it would fall to 0, and
// every device would drop the texture and take it again.

#include "commit_textures.h"

#include <utility>
#include <vector>

#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::commit {

void Textures::Swap(std::vector<scene::Texture>& held,
                    std::vector<scene::Texture> read) {
  Read(read);
  Unread(std::exchange(held, std::move(read)));
}

void Textures::Read(const std::vector<scene::Texture>& textures) {
  for (const scene::Texture& texture : textures) {
    const auto [held, added] = held_->Hold(texture);
    held.second.readers += ReaderCount(1);
    if (added) {
      // The change set views the ledger's copy, which outlives the commit.
      changes_->AddTexture(held.second.id, held.first);
    }
  }
}

void Textures::Unread(const std::vector<scene::Texture>& textures) {
  for (const scene::Texture& texture : textures) {
    HeldTexture* const held = held_->Find(texture);
    if (held == nullptr) {
      continue;
    }
    held->readers -= ReaderCount(1);
    if (held->readers > ReaderCount()) {
      continue;
    }
    held_->Remove(texture, [this](const HeldTexture& removed) {
      changes_->RemoveTexture(removed.id);
    });
  }
}

}  // namespace umbra::render::frontend::commit
