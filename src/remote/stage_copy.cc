// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the copy of the stage applies a change set and writes a snapshot;
// the snapshot is explained in src/remote/stage_copy.h.
//
// 1. Each prim the copy holds is a change set of its own that adds it, and
//    nothing else, in storage of its own.
// 2. The first change set applied is kept as its bytes. A later one, a
//    rebuild, or the ids held first read them, as step 3 applies a change
//    set to a copy that holds nothing, and drop them.
// 3. A change set's bytes are read apart (ReadChangeSetApart), and apply in
//    the order a device commits them: its removals drop the prims they
//    name; a prototype it updates in part is rebuilt by device::Updated
//    (include/umbra/device/change_set.h) from the members its change flags
//    name, viewed in the change set, and the others, viewed in the copy
//    held, then written and read back into storage of its own, which frees
//    the copy before; each prim it adds or updates whole, already alone in
//    storage of its own, takes its id's place. A payload or a prim that
//    does not read back is a fault that ends the process.
// 4. A snapshot is the first change set's bytes while they are kept;
//    otherwise it views every prim held, kind by kind in the order of ids,
//    as the additions of one change set, and writes it into bytes of its
//    own.
// 5. The ids a device holds after later change sets start from the copy's
//    ids, kind by kind; each change set then drops those it removes and
//    adds those it adds, an update keeping its id. A rebuild is the
//    snapshot, with those ids as its removals.

#include "stage_copy.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "change_set_wire.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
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

// What `read` holds: a change set the copy wrote, or the coordinator did,
// read back. What WriteChangeSet writes always reads back; were it not to,
// the copy of the stage would lose prims, and every snapshot after them, so
// the process ends.
template <typename T>
T ReadBack(std::expected<T, core::Error> read) {
  if (!read.has_value()) {
    core::Log(core::LogLevel::kFatal, core::LogComponent::kCluster,
              std::format("the copy of the stage: a change set written could "
                          "not be read back: {}",
                          read.error().message()));
    std::abort();
  }
  return std::move(*read);
}

// The prim `copy` adds, of the kind `kKind` holds: the only one it holds.
template <auto kKind>
const PrimOf<kKind>& OnlyPrim(const ReceivedChangeSet& copy) {
  return (copy.view().*kKind).added.front();
}

// `prim`, of the kind `kKind` holds, in storage of its own: the change set
// that adds it alone, written, then read back.
template <auto kKind>
ReceivedChangeSet Copied(const PrimOf<kKind>& prim) {
  const std::array<PrimOf<kKind>, 1> alone = {prim};
  device::ChangeSet single;
  (single.*kKind).added = alone;
  WireWriter out;
  WriteChangeSet(single, out);
  return ReadBack(ReadChangeSet(Joined(out)));
}

// Drops from `held`, the prims of one kind, those `changes` removes.
template <typename Id, typename Changes>
void Remove(std::map<Id, ReceivedChangeSet>& held, const Changes& changes) {
  for (const Id removed : changes.removed) {
    held.erase(removed);
  }
}

// Puts `prim`, the change set that adds one prim alone, of the kind `kKind`
// holds, into `held` under that prim's id.
template <auto kKind, typename Id>
void AdoptInto(std::map<Id, ReceivedChangeSet>& held, ReceivedChangeSet prim) {
  const Id prim_id = OnlyPrim<kKind>(prim).id;
  held.insert_or_assign(prim_id, std::move(prim));
}

// The views of the prims of `held`, of the kind `kKind` holds, in the
// order of their ids.
template <auto kKind, typename Id>
std::vector<PrimOf<kKind>> ViewsOf(
    const std::map<Id, ReceivedChangeSet>& held) {
  std::vector<PrimOf<kKind>> views;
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

void StageCopy::Apply(Bytes payload) {
  if (holds_ == Holds::kNothing) {
    holds_ = Holds::kFirst;
    first_ = std::move(payload);
    return;
  }
  Unfold();
  ApplyToPrims(*payload);
}

void StageCopy::Unfold() {
  if (holds_ != Holds::kFirst) {
    return;
  }
  holds_ = Holds::kPrims;
  // The copy lets go of the bytes once read; whatever still sends them
  // keeps them until it is done.
  const Bytes first = std::exchange(first_, nullptr);
  ApplyToPrims(*first);
}

void StageCopy::ApplyToPrims(std::span<const std::byte> payload) {
  ChangeSetApart apart = ReadBack(ReadChangeSetApart(payload));
  const device::ChangeSet& changes = apart.rest.view();
  ids_ = changes.ids;
  Remove(prototypes_, changes.prototypes);
  Remove(lights_, changes.lights);
  Remove(materials_, changes.materials);
  Remove(cameras_, changes.cameras);
  Remove(textures_, changes.textures);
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
  for (ReceivedChangeSet& prim : apart.prims) {
    Adopt(std::move(prim));
  }
}

void StageCopy::Adopt(ReceivedChangeSet prim) {
  const device::ChangeSet& alone = prim.view();
  if (!alone.prototypes.added.empty()) {
    AdoptInto<kPrototypes>(prototypes_, std::move(prim));
  } else if (!alone.lights.added.empty()) {
    AdoptInto<&device::ChangeSet::lights>(lights_, std::move(prim));
  } else if (!alone.materials.added.empty()) {
    AdoptInto<&device::ChangeSet::materials>(materials_, std::move(prim));
  } else if (!alone.cameras.added.empty()) {
    AdoptInto<&device::ChangeSet::cameras>(cameras_, std::move(prim));
  } else {
    AdoptInto<&device::ChangeSet::textures>(textures_, std::move(prim));
  }
}

StageCopy::Bytes StageCopy::Snapshot() const {
  if (holds_ == Holds::kFirst) {
    return first_;
  }
  WireWriter out;
  WritePrims(nullptr, out);
  return std::make_shared<const std::vector<std::byte>>(Joined(out));
}

StageCopy::HeldIds StageCopy::HeldAfter(
    std::span<const device::ChangeSet> later) {
  Unfold();
  return {
      .prototypes = IdsAfter(prototypes_, later, kPrototypes),
      .lights = IdsAfter(lights_, later, &device::ChangeSet::lights),
      .materials = IdsAfter(materials_, later, &device::ChangeSet::materials),
      .cameras = IdsAfter(cameras_, later, &device::ChangeSet::cameras),
      .textures = IdsAfter(textures_, later, &device::ChangeSet::textures),
  };
}

void StageCopy::WriteRebuild(const HeldIds& held, WireWriter& out) {
  Unfold();
  WritePrims(&held, out);
}

void StageCopy::WritePrims(const HeldIds* UMBRA_NULLABLE held,
                           WireWriter& out) const {
  // The lists of views live only while the change set is written: the parts
  // view the arrays of the prims held, not the lists.
  const auto prototypes = ViewsOf<kPrototypes>(prototypes_);
  const auto lights = ViewsOf<&device::ChangeSet::lights>(lights_);
  const auto materials = ViewsOf<&device::ChangeSet::materials>(materials_);
  const auto cameras = ViewsOf<&device::ChangeSet::cameras>(cameras_);
  const auto textures = ViewsOf<&device::ChangeSet::textures>(textures_);
  device::ChangeSet changes;
  changes.ids = ids_;
  changes.prototypes.added = prototypes;
  changes.lights.added = lights;
  changes.materials.added = materials;
  changes.cameras.added = cameras;
  changes.textures.added = textures;
  if (held != nullptr) {
    changes.prototypes.removed = held->prototypes;
    changes.lights.removed = held->lights;
    changes.materials.removed = held->materials;
    changes.cameras.removed = held->cameras;
    changes.textures.removed = held->textures;
  }
  WriteChangeSet(changes, out);
}

}  // namespace umbra::remote::internal
