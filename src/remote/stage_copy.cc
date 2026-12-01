// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the copy of the stage applies a change set and writes a snapshot;
// the snapshot is explained in src/remote/stage_copy.h.
//
// 1. Each prim the copy holds is a change set of its own that adds it, and
//    nothing else, read back from the bytes WriteChangeSet wrote of it, so
//    that it lies in storage of its own whatever it was viewed from.
// 2. A change set applies kind by kind: its removals drop the prims they
//    name; a prim it adds or updates whole is copied anew under its id; a
//    prototype it updates in part is rebuilt by device::Updated
//    (include/umbra/device/change_set.h) from the members its change flags
//    name, viewed in the change set, and the others, viewed in the copy
//    held, then copied anew, which frees the copy before. A prim that does
//    not read back is a fault that ends the process.
// 3. A snapshot views every prim held, kind by kind in the order of ids, as
//    the additions of one change set, and writes it as any.
// 4. The ids a device holds after later change sets start from the copy's
//    ids, kind by kind; each change set then drops those it removes and
//    adds those it adds, an update keeping its id. A rebuild is the
//    snapshot, with those ids as its removals.

#include "stage_copy.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <map>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "change_set_wire.h"
#include "umbra/core/log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "wire.h"

namespace umbra::remote::internal {

namespace {

// The member of a ChangeSet that holds the prototypes' changes.
constexpr auto kPrototypes = &device::ChangeSet::prototypes;

// The bytes `out` wrote, in one array.
std::vector<std::byte> Joined(WireWriter& out) {
  std::vector<std::byte> bytes;
  bytes.reserve(static_cast<std::size_t>(out.size()));
  for (const std::span<const std::byte> part : out.parts()) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  return bytes;
}

// The type of the prims of the kind that `kKind`, a member of ChangeSet,
// holds the changes of.
template <auto kKind>
using ViewOf = std::remove_cvref_t<
    decltype((std::declval<device::ChangeSet>().*kKind).added.front())>;

// The prim `copy` adds, of the kind `kKind` holds: the only one it holds.
template <auto kKind>
const ViewOf<kKind>& OnlyPrim(const ReceivedChangeSet& copy) {
  return (copy.view().*kKind).added.front();
}

// `prim`, of the kind `kKind` holds, in storage of its own: the change set
// that adds it alone, written, then read back.
template <auto kKind>
ReceivedChangeSet Copied(const ViewOf<kKind>& prim) {
  const std::array<ViewOf<kKind>, 1> alone = {prim};
  device::ChangeSet single;
  (single.*kKind).added = alone;
  WireWriter out;
  WriteChangeSet(single, out);
  auto read = ReadChangeSet(Joined(out));
  // What WriteChangeSet writes always reads back; were it not to, the copy
  // of the stage would lose the prim, and every snapshot after with it.
  if (!read.has_value()) {
    core::Log(core::LogLevel::kFatal, core::LogComponent::kCluster,
              std::format("the copy of the stage: a prim written could not "
                          "be read back: {}",
                          read.error().message()));
    std::abort();
  }
  return std::move(*read);
}

// Applies `changes` to `held`, the prims of the kind `kKind` holds, each
// added or updated whole.
template <auto kKind, typename Id, typename View>
void ApplyWhole(std::map<Id, ReceivedChangeSet>& held,
                const device::Changes<View, Id>& changes) {
  for (const Id removed : changes.removed) {
    held.erase(removed);
  }
  for (const View& updated : changes.updated) {
    held.insert_or_assign(updated.id, Copied<kKind>(updated));
  }
  for (const View& added : changes.added) {
    held.insert_or_assign(added.id, Copied<kKind>(added));
  }
}

// The views of the prims of `held`, of the kind `kKind` holds, in the
// order of their ids.
template <auto kKind, typename Id>
std::vector<ViewOf<kKind>> ViewsOf(
    const std::map<Id, ReceivedChangeSet>& held) {
  std::vector<ViewOf<kKind>> views;
  views.reserve(held.size());
  for (const ReceivedChangeSet& copy : std::views::values(held)) {
    views.push_back(OnlyPrim<kKind>(copy));
  }
  return views;
}

// The ids of `held`, the prims of one kind, then of each of `later`'s
// changes of that kind, `kind` of each, applied in order.
template <typename Id, typename Kind>
std::vector<Id> IdsAfter(const std::map<Id, ReceivedChangeSet>& held,
                         std::span<const device::ChangeSet> later, Kind kind) {
  std::vector<Id> ids;
  ids.reserve(held.size());
  for (const Id kept : std::views::keys(held)) {
    ids.push_back(kept);
  }
  for (const device::ChangeSet& changes : later) {
    const auto& of_kind = changes.*kind;
    std::erase_if(ids, [&](Id removed) {
      return std::ranges::contains(of_kind.removed, removed);
    });
    for (const auto& added : of_kind.added) {
      ids.push_back(added.id);
    }
  }
  return ids;
}

}  // namespace

void StageCopy::Apply(const device::ChangeSet& changes) {
  ids_ = changes.ids;
  for (const device::PrototypeId removed : changes.prototypes.removed) {
    prototypes_.erase(removed);
  }
  for (const device::UpdatedPrototype& update : changes.prototypes.updated) {
    // A change set updates only a prototype every device holds.
    const auto found = prototypes_.find(update.prototype.id);
    if (found == prototypes_.end()) {
      continue;
    }
    // The update views the copy held, which is replaced only once the new
    // one is made.
    ReceivedChangeSet updated = Copied<kPrototypes>(
        device::Updated(OnlyPrim<kPrototypes>(found->second), update));
    found->second = std::move(updated);
  }
  for (const device::Prototype& added : changes.prototypes.added) {
    prototypes_.insert_or_assign(added.id, Copied<kPrototypes>(added));
  }
  ApplyWhole<&device::ChangeSet::lights>(lights_, changes.lights);
  ApplyWhole<&device::ChangeSet::materials>(materials_, changes.materials);
  ApplyWhole<&device::ChangeSet::cameras>(cameras_, changes.cameras);
  ApplyWhole<&device::ChangeSet::textures>(textures_, changes.textures);
}

void StageCopy::WriteSnapshot(WireWriter& out) const {
  // The lists of views live only while the snapshot is written: the parts
  // view the arrays of the prims held, not the lists.
  const auto prototypes = ViewsOf<kPrototypes>(prototypes_);
  const auto lights = ViewsOf<&device::ChangeSet::lights>(lights_);
  const auto materials = ViewsOf<&device::ChangeSet::materials>(materials_);
  const auto cameras = ViewsOf<&device::ChangeSet::cameras>(cameras_);
  const auto textures = ViewsOf<&device::ChangeSet::textures>(textures_);
  device::ChangeSet snapshot;
  snapshot.ids = ids_;
  snapshot.prototypes.added = prototypes;
  snapshot.lights.added = lights;
  snapshot.materials.added = materials;
  snapshot.cameras.added = cameras;
  snapshot.textures.added = textures;
  WriteChangeSet(snapshot, out);
}

StageCopy::HeldIds StageCopy::HeldAfter(
    std::span<const device::ChangeSet> later) const {
  return {
      .prototypes = IdsAfter(prototypes_, later, kPrototypes),
      .lights = IdsAfter(lights_, later, &device::ChangeSet::lights),
      .materials = IdsAfter(materials_, later, &device::ChangeSet::materials),
      .cameras = IdsAfter(cameras_, later, &device::ChangeSet::cameras),
      .textures = IdsAfter(textures_, later, &device::ChangeSet::textures),
  };
}

void StageCopy::WriteRebuild(const HeldIds& held, WireWriter& out) const {
  // As WriteSnapshot, with the removals.
  const auto prototypes = ViewsOf<kPrototypes>(prototypes_);
  const auto lights = ViewsOf<&device::ChangeSet::lights>(lights_);
  const auto materials = ViewsOf<&device::ChangeSet::materials>(materials_);
  const auto cameras = ViewsOf<&device::ChangeSet::cameras>(cameras_);
  const auto textures = ViewsOf<&device::ChangeSet::textures>(textures_);
  device::ChangeSet rebuild;
  rebuild.ids = ids_;
  rebuild.prototypes.added = prototypes;
  rebuild.prototypes.removed = held.prototypes;
  rebuild.lights.added = lights;
  rebuild.lights.removed = held.lights;
  rebuild.materials.added = materials;
  rebuild.materials.removed = held.materials;
  rebuild.cameras.added = cameras;
  rebuild.cameras.removed = held.cameras;
  rebuild.textures.added = textures;
  rebuild.textures.removed = held.textures;
  WriteChangeSet(rebuild, out);
}

}  // namespace umbra::remote::internal
