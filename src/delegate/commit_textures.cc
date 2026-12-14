// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference counts of the textures the devices hold.
//
// How a reader changes its textures:
//   1. Count a reader of each texture it now reads, adding to the change
//      set each texture no one read before.
//   2. Then count a reader less of each it read, removing each texture no
//      one reads any more. Counting the new ones first keeps a texture
//      both read and still read from being removed and added again.

#include "commit_textures.h"

#include <utility>
#include <vector>

#include "host_copy.h"
#include "ledger.h"

namespace umbra::delegate::internal {

void Textures::Swap(std::vector<host::Texture>& held,
                    std::vector<host::Texture> read) {
  Read(read);
  Unread(std::exchange(held, std::move(read)));
}

void Textures::Read(const std::vector<host::Texture>& textures) {
  for (const host::Texture& texture : textures) {
    const auto [held, added] = held_->Hold(texture);
    ++held.second.readers;
    if (added) {
      // The change set views the ledger's copy, which outlives the commit.
      changes_->AddTexture(held.second.id, held.first);
    }
  }
}

void Textures::Unread(const std::vector<host::Texture>& textures) {
  for (const host::Texture& texture : textures) {
    HeldTexture* const held = held_->Find(texture);
    if (held == nullptr || --held->readers > 0) {
      continue;
    }
    held_->Remove(texture, [this](const HeldTexture& removed) {
      changes_->RemoveTexture(removed.id);
    });
  }
}

}  // namespace umbra::delegate::internal
