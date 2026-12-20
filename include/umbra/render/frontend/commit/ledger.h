// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The ledger records what the devices hold after a commit. The next commit
// starts from it, so the change set gives the devices only what changed
// (docs/adr/0013-devices-render-from-their-own-memory.md). Each kind of prim
// is a held table, by key. Its ids are dense, and an id is reused once freed.
//
// The devices keep no names. A device holds each prim in a table indexed by
// the prim's id, and the id is the same on every device. Prims refer to
// other prims by id:
//
// - an instance to its prototype;
// - a mesh to its materials;
// - a material to its textures.
//
// The ledger is the host's side of that agreement. A commit compares the
// prims that Hydra synced with what the ledger holds:
//
// - a prim not held is added under a new id;
// - a prim held is updated when it changed;
// - a prim held that is gone is removed, and its id is freed.
//
// The change set carries only those differences
// (include/umbra/render/frontend/commit/views.h). The devices keep what they
// hold between commits.
//
// Ids stay dense, so a device's tables are arrays as long as the id count.
// A freed id is taken again before a new one. The commit that frees an id
// does not take it again. So no change set both removes and adds the same
// id, and a device may apply removals and additions in any order.
//
// The ledger holds a texture or a material while something reads it. Each
// counts its readers, and the commit removes it when the count falls to 0.
// The ledger holds a texture once, by its file and color space, however many
// materials and lights read it.
//
// The ledger may also keep a change set check
// (include/umbra/device/validation/change_set_check.h). It does so when the
// device component logs at debug level as the ledger is made. The check records
// what the devices hold from the change sets alone. Each change set built
// against the ledger must agree with it.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/validation/change_set_check.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

namespace pxr = PXR_NS;

// The dense ids of one kind of prim. A freed id is taken again, but not
// before the next commit. Every id taken is below count(). The ids below
// count() that are not taken are free or freed.
template <typename Id>
class IdPool {
 public:
  // Takes a free id, or else the next new one. Reusing ids keeps the
  // devices' tables no longer than the most prims held at once.
  [[nodiscard]] Id Take() {
    if (!free_.empty()) {
      const Id taken = free_.back();
      free_.pop_back();
      return taken;
    }
    const auto taken = static_cast<Id>(count_.Value());
    count_ += contract::prim::IdCount<Id>(1);
    return taken;
  }

  // Frees `freed`. A later commit may take it again.
  void Free(Id freed) { freed_.push_back(freed); }

  // Makes the ids freed by this commit free for the next.
  void Recycle() {
    free_.insert(free_.end(), freed_.begin(), freed_.end());
    freed_.clear();
  }

  // The number of ids. Every id taken is below it.
  [[nodiscard]] contract::prim::IdCount<Id> count() const { return count_; }

 private:
  // One more than the highest id ever taken.
  contract::prim::IdCount<Id> count_;
  // The ids freed by earlier commits. Take reuses them, last freed first.
  std::vector<Id> free_;
  // The ids freed by this commit. Take does not reuse them until Recycle.
  std::vector<Id> freed_;
};

// The prims of one kind that the devices hold, by key. Each `Held` has the
// id taken when it was added, `Held::id`. The table frees the id when it
// removes the prim. `Held` also keeps what the commit must know of the prim
// between commits, such as what the prim reads.
template <typename Key, typename Held>
class HeldTable {
 public:
  // The id type of this kind of prim (contract::prim::PrototypeId, ...).
  using Id = decltype(Held::id);
  // A prim held, with its key.
  using Entry = std::pair<const Key, Held>;

  // The prim held at `key`, or null. The pointer is valid until the table
  // removes the prim.
  [[nodiscard]] Held* UMBRA_NULLABLE Find(const Key& key) UMBRA_LIFETIMEBOUND {
    const auto found = held_.find(key);
    return found == held_.end() ? nullptr : &found->second;
  }
  [[nodiscard]] const Held* UMBRA_NULLABLE
  Find(const Key& key) const UMBRA_LIFETIMEBOUND {
    const auto found = held_.find(key);
    return found == held_.end() ? nullptr : &found->second;
  }

  // The prim held at `key`. The table must hold it.
  [[nodiscard]] Held& at(const Key& key) UMBRA_LIFETIMEBOUND {
    return held_.at(key);
  }
  [[nodiscard]] const Held& at(const Key& key) const UMBRA_LIFETIMEBOUND {
    return held_.at(key);
  }

  // The prim at `key`, and whether the table added it. A prim not held is
  // added with an id of its own. The commit then adds an added prim to the
  // change set, and updates any other.
  std::pair<Entry&, bool> Hold(const Key& key) UMBRA_LIFETIMEBOUND {
    const auto [held, added] = held_.try_emplace(key);
    if (added) {
      held->second.id = ids_.Take();
    }
    return {*held, added};
  }

  // Removes the prim held at `key`, if any. It calls `release(held)`, then
  // frees the id. `release` gives the change set the removal, and stops the
  // prim's reads of other prims.
  template <typename Release>
  void Remove(const Key& key, Release release) {
    const auto held = held_.find(key);
    if (held == held_.end()) {
      return;
    }
    release(std::as_const(held->second));
    ids_.Free(held->second.id);
    held_.erase(held);
  }

  // Removes, as Remove does, every prim held for which `gone(key, held)` is
  // true.
  template <typename Gone, typename Release>
  void RemoveIf(Gone gone, Release release) {
    std::erase_if(held_, [&](const Entry& entry) {
      if (!gone(entry.first, entry.second)) {
        return false;
      }
      release(entry.second);
      ids_.Free(entry.second.id);
      return true;
    });
  }

  // Removes, as Remove does, every prim held whose key `present` does not
  // contain.
  template <typename Present, typename Release>
  void RemoveMissing(const Present& present, Release release) {
    RemoveIf(
        [&present](const Key& key, const Held& /*held*/) {
          return !present.contains(key);
        },
        release);
  }

  // The prims held, in the order of their keys.
  [[nodiscard]] auto begin() const UMBRA_LIFETIMEBOUND { return held_.begin(); }
  [[nodiscard]] auto end() const UMBRA_LIFETIMEBOUND { return held_.end(); }

  // The number of ids. Every id taken is below it.
  [[nodiscard]] contract::prim::IdCount<Id> id_count() const {
    return ids_.count();
  }

  // Makes the ids that this commit freed free for the next commit.
  void Recycle() { ids_.Recycle(); }

 private:
  // The prims held, by key.
  std::map<Key, Held> held_;
  // The ids of this kind.
  IdPool<Id> ids_;
};

// Is the tag of the reads of a held texture or material: each material or
// light that reads a texture, and each prototype's entry that names a
// material.
struct Reader {
  using Rep = std::uint64_t;
};

// How many reads a held texture or material has.
using ReaderCount = base::quantity::Count<Reader>;

// A camera that the devices hold. A camera reads nothing, so the commit
// keeps only its id.
struct HeldCamera {
  contract::prim::CameraId id{};
};

// A texture that the devices hold: its id, and the count of its readers.
struct HeldTexture {
  contract::prim::TextureId id{};
  // The number of reads of the texture that materials and lights hold. The
  // commit removes the texture at 0.
  ReaderCount readers;
};

// A prototype that the devices hold: its id, and the keys of its materials.
struct HeldPrototype {
  contract::prim::PrototypeId id{};
  // The keys in the ledger's materials of the materials that the prototype
  // reads, in the order of scene::Mesh::materials. The prototype stops
  // reading them when it changes material or is removed.
  std::vector<std::string> materials;
};

// A material that the devices hold: its id, the textures it reads, and the
// count of prototypes that read it.
struct HeldMaterial {
  contract::prim::MaterialId id{};
  // The textures that the material reads. Each read counts in that
  // texture's readers.
  std::vector<scene::Texture> textures;
  // The number of entries of the prototypes' materials that name the
  // material. The commit removes one of umbra's own materials at 0. It
  // removes a material prim only when Hydra destroys the prim.
  ReaderCount readers;
};

// A light that the devices hold: its id, and the textures it reads.
struct HeldLight {
  contract::prim::LightId id{};
  // The textures that the light reads. Each read counts in that texture's
  // readers.
  std::vector<scene::Texture> textures;
};

// The textures held, by file and color space. Every reader of the same
// texels shares one entry.
using HeldTextures = HeldTable<scene::Texture, HeldTexture>;

// The ledger: what the devices hold after a commit, which the next commit
// starts from. It holds each prim by its path, with what the prim reads. It
// holds a material by the path of its prim, or by the name of one of
// umbra's own materials.
struct Ledger {
  // The meshes that the devices hold as prototypes, by the path of their
  // prim.
  HeldTable<pxr::SdfPath, HeldPrototype> prototypes;
  // The lights that the devices hold, by the path of their prim.
  HeldTable<pxr::SdfPath, HeldLight> lights;
  // The materials that the devices hold, by the path of their prim or the
  // name of one of umbra's own.
  HeldTable<std::string, HeldMaterial> materials;
  // The cameras that the devices hold, by the path of their prim.
  HeldTable<pxr::SdfPath, HeldCamera> cameras;
  // The textures that the devices hold, by file and color space.
  HeldTextures textures;
  // The shutter that the prims were sampled over. It is empty before the
  // first commit. A commit whose shutter differs places every camera again.
  std::optional<scene::Shutter> shutter;
  // The warnings logged. A later commit does not log them again.
  std::set<std::string> warnings;
  // The check of every change set built against the ledger. It records what
  // the devices hold, apart from the ledger. It exists when the device
  // component logs at debug level as the ledger is made, and is null
  // otherwise. It is made with the ledger, so it sees every change set from
  // the first.
  std::unique_ptr<device::validation::ChangeSetCheck> check =
      base::diagnostic::IsLogEnabled(base::diagnostic::LogComponent::kDevice,
                                     base::diagnostic::LogLevel::kDebug)
          ? std::make_unique<device::validation::ChangeSetCheck>()
          : nullptr;

  // The number of ids of each kind, which sizes each device's tables.
  [[nodiscard]] contract::prim::IdCounts id_counts() const {
    return {
        .prototypes = prototypes.id_count(),
        .lights = lights.id_count(),
        .materials = materials.id_count(),
        .cameras = cameras.id_count(),
        .textures = textures.id_count(),
    };
  }

  // Makes the ids that this commit freed free for the next commit. It is
  // called once every device has committed.
  void Recycle() {
    prototypes.Recycle();
    lights.Recycle();
    materials.Recycle();
    cameras.Recycle();
    textures.Recycle();
  }
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
