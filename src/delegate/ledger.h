// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The ledger: what the devices hold after a commit, which the next one
// starts from, so that it gives them only what changed
// (docs/adr/0013-devices-render-from-their-own-memory.md). Each kind of
// prim is a held table, by key, whose ids are dense and reused once freed.
//
// The devices keep no names: they hold each prim in a table indexed by its
// id, the same id on every device, and refer to other prims by id (an
// instance to its prototype, a mesh to its materials, a material to its
// textures). The ledger is the host's side of that agreement. A commit
// compares the prims Hydra synced with what the ledger holds: a prim not
// held is added under a new id, a prim held is updated when it changed,
// and a prim held that is gone is removed and its id freed. The change set
// carries those differences only (src/delegate/views.h), since devices
// keep what they hold between commits.
//
// Ids stay dense, so that a device's tables are arrays as long as the id
// count: a freed id is taken again before a new one. It is not taken again
// in the commit that freed it, so that no change set both removes and adds
// the same id, and a device may apply removals and additions in any order.
//
// Textures and materials are held while something reads them: each counts
// its readers, and the commit removes it when the count falls to 0. A
// texture is held once by its file and color space however many materials
// and lights read it.
//
// When the device component logs at debug level as it is made, the ledger
// also keeps a change set check (include/umbra/device/change_set_check.h):
// a record of what the devices hold made from the change sets alone, which
// each change set built against the ledger must agree with.

#ifndef UMBRA_DELEGATE_LEDGER_H_
#define UMBRA_DELEGATE_LEDGER_H_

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

#include "host_copy.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/change_set_check.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The ids of one kind, dense: an id freed is taken again, but not before
// the next commit. Every id taken is below count(), and the ids below it
// that are not taken are free or freed.
template <typename Id>
class IdPool {
 public:
  // A free id, or the next one: reusing ids keeps the devices' tables no
  // longer than the most prims held at once.
  [[nodiscard]] Id Take() {
    if (!free_.empty()) {
      const Id taken = free_.back();
      free_.pop_back();
      return taken;
    }
    return static_cast<Id>(count_++);
  }

  // Frees `freed`, for a later commit.
  void Free(Id freed) { freed_.push_back(freed); }

  // Makes the ids freed by this commit free for the next.
  void Recycle() {
    free_.insert(free_.end(), freed_.begin(), freed_.end());
    freed_.clear();
  }

  // The number of ids: every id taken is below it.
  [[nodiscard]] std::uint32_t count() const { return count_; }

 private:
  // One more than the highest id ever taken.
  std::uint32_t count_ = 0;
  // The ids freed by earlier commits, which Take reuses, last freed first.
  std::vector<Id> free_;
  // The ids freed by this commit, which Take may not reuse until Recycle.
  std::vector<Id> freed_;
};

// The prims of one kind the devices hold, by key: each `Held` has the id
// taken when it was added, `Held::id`, which is freed when it is removed.
// `Held` also keeps what the commit must know of the prim between commits,
// such as what it reads.
template <typename Key, typename Held>
class HeldTable {
 public:
  // The id type of this kind of prim (device::PrototypeId, ...).
  using Id = decltype(Held::id);
  // A prim held, with its key.
  using Entry = std::pair<const Key, Held>;

  // The prim held at `key`, or null; valid until it is removed.
  [[nodiscard]] Held* UMBRA_NULLABLE Find(const Key& key) UMBRA_LIFETIMEBOUND {
    const auto found = held_.find(key);
    return found == held_.end() ? nullptr : &found->second;
  }
  [[nodiscard]] const Held* UMBRA_NULLABLE
  Find(const Key& key) const UMBRA_LIFETIMEBOUND {
    const auto found = held_.find(key);
    return found == held_.end() ? nullptr : &found->second;
  }

  // The prim held at `key`, which must be.
  [[nodiscard]] Held& at(const Key& key) UMBRA_LIFETIMEBOUND {
    return held_.at(key);
  }
  [[nodiscard]] const Held& at(const Key& key) const UMBRA_LIFETIMEBOUND {
    return held_.at(key);
  }

  // The prim at `key`, added with an id of its own when it is not held, and
  // whether it was: the commit then adds it, and otherwise updates it.
  std::pair<Entry&, bool> Hold(const Key& key) UMBRA_LIFETIMEBOUND {
    const auto [held, added] = held_.try_emplace(key);
    if (added) {
      held->second.id = ids_.Take();
    }
    return {*held, added};
  }

  // Removes the prim held at `key`, if any: `release(held)`, then frees its
  // id. `release` gives the change set the removal and lets go of what the
  // prim read.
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

  // Removes, as Remove does, every prim held for which `gone(key, held)`.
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

  // The number of ids: every id taken is below it.
  [[nodiscard]] std::uint32_t id_count() const { return ids_.count(); }

  // Makes the ids the commit freed free for the next.
  void Recycle() { ids_.Recycle(); }

 private:
  // The prims held, by key.
  std::map<Key, Held> held_;
  // The ids of this kind.
  IdPool<Id> ids_;
};

// A camera the devices hold: a camera reads nothing, so its id is all the
// commit keeps.
struct HeldCamera {
  device::CameraId id{};
};

// A texture the devices hold: its id, and the materials and lights that
// read it.
struct HeldTexture {
  device::TextureId id{};
  // How many reads of it the materials and lights hold; it is removed at 0.
  std::size_t readers = 0;
};

// A prototype the devices hold: its id, and the keys of its materials.
struct HeldPrototype {
  device::PrototypeId id{};
  // The keys, in the ledger's materials, of the materials it reads, in the
  // order of host::Mesh::materials; it gives up reading them when it
  // changes material or is removed.
  std::vector<std::string> materials;
};

// A material the devices hold: its id, the textures it reads, and the
// prototypes that read it.
struct HeldMaterial {
  device::MaterialId id{};
  // The textures it reads, each read counted in that texture's readers.
  std::vector<host::Texture> textures;
  // How many entries of the prototypes' materials name it; one of umbra's
  // own materials is removed at 0, a material prim only when destroyed.
  std::size_t readers = 0;
};

// A light the devices hold: its id, and the textures it reads.
struct HeldLight {
  device::LightId id{};
  // The textures it reads, each read counted in that texture's readers.
  std::vector<host::Texture> textures;
};

// The textures held, by file and color space: one entry for every reader
// of the same texels.
using HeldTextures = HeldTable<host::Texture, HeldTexture>;

// What the devices hold after a commit, which the next one starts from: each
// prim by its path, and what it reads. A material is held by the path of its
// prim, or by the name of one of umbra's.
struct Ledger {
  // The meshes the devices hold as prototypes, by the path of their prim.
  HeldTable<pxr::SdfPath, HeldPrototype> prototypes;
  // The lights the devices hold, by the path of their prim.
  HeldTable<pxr::SdfPath, HeldLight> lights;
  // The materials the devices hold, by the path of their prim or the name
  // of one of umbra's.
  HeldTable<std::string, HeldMaterial> materials;
  // The cameras the devices hold, by the path of their prim.
  HeldTable<pxr::SdfPath, HeldCamera> cameras;
  HeldTextures textures;
  // The shutter the prims were sampled over; none before the first commit.
  // A commit whose shutter differs places every camera again.
  std::optional<host::Shutter> shutter;
  // The warnings logged: a later commit does not log them again.
  std::set<std::string> warnings;
  // The check of every change set built against the ledger, which records
  // what the devices hold apart from it, when the device component logs at
  // debug level as the ledger is made; null otherwise. Made with the
  // ledger, so that it sees every change set from the first.
  std::unique_ptr<device::ChangeSetCheck> check =
      core::IsLogEnabled(core::LogComponent::kDevice, core::LogLevel::kDebug)
          ? std::make_unique<device::ChangeSetCheck>()
          : nullptr;

  // The number of ids of each kind, which sizes each device's tables.
  [[nodiscard]] device::IdCounts id_counts() const {
    return {
        .prototypes = prototypes.id_count(),
        .lights = lights.id_count(),
        .materials = materials.id_count(),
        .cameras = cameras.id_count(),
        .textures = textures.id_count(),
    };
  }

  // Makes the ids the commit freed free for the next; called once every
  // device has committed.
  void Recycle() {
    prototypes.Recycle();
    lights.Recycle();
    materials.Recycle();
    cameras.Recycle();
    textures.Recycle();
  }
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_LEDGER_H_
