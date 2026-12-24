// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The ledger: the host's record of what the devices hold after a commit. This
// file owns what the ledger is, how a prim gets its id and gives it back, and
// how the readers of a texture or a material are counted.
//
// The problem. Each device keeps a copy of the scene, and a commit gives it
// only what changed (include/umbra/render/frontend/commit/commit.h). To know
// what changed, the commit has to know what the devices already hold. It could
// ask them. But they may still be busy with the frame before.
//
// The solution. The host writes down what it gave them. For each kind of prim,
// the ledger holds a table, with one entry per prim that the devices hold. A
// mesh, a light, a camera or a material is found by the path of its prim. The
// commit goes through the prims, and looks each one up:
//
// - a prim that the ledger does not hold is added, under a new id;
// - a prim that it holds is updated, if it changed;
// - a prim that it holds, and that is gone from the scene, is removed.
//
// Only these differences go into the change set
// (include/umbra/render/frontend/commit/views.h). The ledger does not hold the
// values of a prim, such as its points. So it does not tell whether a prim
// changed. The prim itself remembers that, from its sync.
//
// Ids. The change set names a prim by its id, not by its path. An id is a whole
// number, counted from 0 for each kind of prim, and the same on every device.
// It is short, and finding a prim by its id takes no search. Prims name one
// another by id too:
//
// - a prototype, which is a mesh and its instances, names its materials;
// - a material names its textures;
// - a light names its texture, and a dome light its portals.
//
// The ids are dense: the ledger leaves as few numbers unused as it can. A
// device keeps its prims in a table with one slot per id
// (include/umbra/device/memory/id_table.h), so an unused number is an empty
// slot. That is why the ledger gives a freed id to a later prim before it makes
// a new one. Here are three frames of a scene, with the id of each mesh:
//
//   mesh            frame 1    frame 2    frame 3
//   /World/Bench       ·          ·       2  add
//   /World/Car      0  add     0  update  0
//   /World/Lamp        ·       3  add     3
//   /World/Road     1  add     1          1
//   /World/Tree     2  add     2  remove     ·
//
// In frame 2 the car moves, the tree goes and a lamp comes. The road does not
// change, so the change set does not name it. In frame 3 a bench comes, and
// takes the id that the tree had.
//
// The lamp did not take id 2, though the tree left in the same frame. The
// commit that frees an id does not give it out again. Only the next commit may.
// So no change set both removes and adds the same id, and a device may apply
// the removals and the additions in any order.
//
// Counting readers. Several prims may read the same texture or material. The
// devices hold it once, and it has to stay until nobody reads it. So the ledger
// counts its readers. Here the count is in parentheses:
//
//   prototypes            materials               textures
//
//   /World/Table ──┐
//                  ├───▶ /World/Wood (2) ────▶ wood.exr (1)
//   /World/Chair ──┘
//
// - A texture is held while something reads it: a material or a light. The
//   commit removes it when its count falls to 0. A texture is one entry for
//   each file and color space, however many materials and lights read it.
// - One of umbra's own materials is held while a prototype reads it.
// - The material of a material prim is held for as long as the prim exists,
//   read or not. When the prim is gone, the material stays until no prototype
//   reads it.
//
// In the drawing, the scene loses the material prim /World/Wood. Its material
// goes only once the table and the chair both have another. Then the count of
// wood.exr falls to 0, and the texture goes with it.
//
// The check. A mistake in this record would make the devices render the wrong
// prim, and nothing would say so. So the ledger may keep a change set check
// (include/umbra/device/validation/change_set_check.h). The check keeps a
// record of its own, made from the change sets alone, and each new change set
// must agree with it. The ledger has a check when the device component logs at
// debug level as the ledger is made.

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

// Gives out the ids of one kind of prim, and takes them back. Every id taken
// is below count(). An id below count() that is not taken is in one of two
// states:
// - free: an earlier commit freed it, and Take may give it out;
// - freed: this commit freed it, and Take leaves it alone until Recycle.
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
// removes the prim. `Held` also keeps what a later commit has to know of the
// prim, such as the textures it reads.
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
  // material. A mesh that names it for itself and for a GeomSubset counts
  // twice. At 0, the commit removes one of umbra's own materials. It removes
  // the material of a prim only at 0 and once Hydra has destroyed the prim.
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

  // Makes the ids that this commit freed free for the next commit. The
  // commit calls it once the change set is built and checked. The next
  // commit begins only after every device has committed this one, so no
  // device ever holds two prims under one id.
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
