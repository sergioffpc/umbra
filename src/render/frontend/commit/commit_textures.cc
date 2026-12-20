// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference counts of the textures the devices hold.
//
// How a reader changes its textures:
// 1. Count one more reader of each texture it now reads. Add to the change
//    set each texture that no one read before.
// 2. Count one reader less of each texture it read before. Remove each
//    texture that no one reads any more.
//
// Counting the new textures first matters for a texture in both lists. It
// is never removed and added again.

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
