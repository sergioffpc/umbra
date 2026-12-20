// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check runs a check. The check logs the change set, and
// applies its ids to a copy of its state. It checks and records each kind in
// the order that references point. It keeps the copy when every rule holds.
//
// A change set gives the prims added, updated and removed, by id. It applies
// the removals, then the updates, then the additions
// (include/umbra/contract/prim/change_set.h,
// include/umbra/device/memory/id_table.h). src/device/validation/check_state.h
// says what the check holds of each prim, and how it digests what it holds.
//
// A check runs in five steps:
//
// 1. Log what the change set holds:
//    a. a summary, at debug level;
//    b. each prim added, at trace level;
//    c. each prim updated or removed, at debug level. A removed prim is
//       named by the path the check held for it before the change set.
// 2. Copy the state, and apply the ids of every kind to the copy. ApplyIds
//    applies the removals, updates and additions. Then each table shrinks to
//    its kind's id count. Ids are applied before any content is checked,
//    since a prim may refer to another that the same change set adds.
// 3. Check the content of every prim added or updated, and record it into
//    its slot. The kinds go in the order that references point:
//    a. textures, which refer to nothing;
//    b. cameras;
//    c. materials and lights, which refer to textures;
//    d. prototypes, which refer to materials. An updated prototype is
//       checked against its record: its flags, the members they name, and
//       the sizes it keeps from earlier change sets.
// 4. Check every reference that the kept prims make. A prototype not updated
//    may read a material that this change set removed. A dome light may name
//    a portal that this change set removed.
// 5. When every check passes, replace the state with the copy. Log what the
//    state holds, with its digest. Otherwise drop the copy and fail. The
//    check then holds what it held before.

#include "umbra/device/validation/change_set_check.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "check_prototype.h"
#include "check_replaced_prims.h"
#include "check_result.h"
#include "check_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/id_table.h"

namespace umbra::device::validation {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using internal::CheckCamera;
using internal::Checked;
using internal::CheckLight;
using internal::CheckMaterial;
using internal::CheckPrototype;
using internal::CheckTexture;
using internal::CheckUpdate;
using internal::Inconsistent;
using internal::kPortalShape;
using internal::LightRecord;
using internal::Lights;
using internal::Materials;
using internal::PrototypeName;
using internal::PrototypeRecord;
using internal::Record;
using internal::RecordOf;
using internal::State;
using internal::StateDigest;
using internal::TextureRecord;

// The error of `error`, an id of `kind`, whose ids are below `count`.
std::unexpected<Error> Inconsistent(const memory::IdError& error,
                                    std::string_view kind,
                                    std::uint32_t count) {
  switch (error.fault) {
    case memory::IdFault::kOutOfRange:
      return Inconsistent(std::format(
          "{} {}: its id is not below their count, {}", kind, error.id, count));
    case memory::IdFault::kRemovedNotHeld:
      return Inconsistent(
          std::format("{} {}: removed, and not held", kind, error.id));
    case memory::IdFault::kUpdatedNotHeld:
      return Inconsistent(std::format("{} {}: updated, and not held or removed",
                                      kind, error.id));
    case memory::IdFault::kUpdatedTwice:
      return Inconsistent(std::format("{} {}: updated twice", kind, error.id));
    case memory::IdFault::kAddedHeld:
      return Inconsistent(
          std::format("{} {}: added, and already held", kind, error.id));
    case memory::IdFault::kHeldOutOfRange:
      break;
  }
  return Inconsistent(
      std::format("{} {}: still held, and its id is not below their count, {}",
                  kind, error.id, count));
}

// Applies the ids of `changes` to `table`, then drops the room for the ids
// not below `count`. Fails in these cases:
//
// - an id is not below `count`;
// - an id is removed or updated that `table` does not hold;
// - an id is added that `table` holds;
// - an id not below `count` is still held once the ids are applied.
template <typename Changes, typename Record, typename Id>
Checked Apply(std::string_view kind, contract::prim::IdCount<Id> count,
              const Changes& changes, memory::IdTable<Record, Id>& table) {
  if (auto applied = memory::ApplyIds(changes, count, table).and_then([&] {
        return table.Shrink(count);
      });
      !applied.has_value()) {
    return Inconsistent(applied.error(), kind, count.Value());
  }
  return {};
}

// "prototype", "light", ... : the kind of `View`, as messages name it.
template <typename View>
constexpr std::string_view KindName() {
  if constexpr (std::is_same_v<View, contract::prim::Light>) {
    return "light";
  } else if constexpr (std::is_same_v<View, contract::prim::MaterialNetwork>) {
    return "material";
  } else if constexpr (std::is_same_v<View, contract::prim::Camera>) {
    return "camera";
  } else {
    static_assert(std::is_same_v<View, contract::prim::Texture>);
    return "texture";
  }
}

// The flags of `changes`, by name: "placement, points".
std::string FlagNames(contract::prim::ChangeFlags changes) {
  struct FlagName {
    contract::prim::ChangeFlags flag;
    std::string_view name;
  };
  static constexpr std::array<FlagName, 6> kNames = {
      FlagName{
          .flag = contract::prim::ChangeFlags::kPlacement,
          .name = "placement",
      },
      FlagName{.flag = contract::prim::ChangeFlags::kPoints, .name = "points"},
      FlagName{
          .flag = contract::prim::ChangeFlags::kTopology,
          .name = "topology",
      },
      FlagName{
          .flag = contract::prim::ChangeFlags::kPrimvars,
          .name = "primvars",
      },
      FlagName{
          .flag = contract::prim::ChangeFlags::kMaterials,
          .name = "materials",
      },
      FlagName{
          .flag = contract::prim::ChangeFlags::kEmission,
          .name = "emission",
      },
  };
  std::string names;
  for (const auto& [flag, name] : kNames) {
    if (contract::prim::HasAny(changes, flag)) {
      names += std::format("{}{}", names.empty() ? "" : ", ", name);
    }
  }
  return names;
}

// "1 camera", "12 prototypes".
std::string Counted(std::size_t count, std::string_view noun) {
  return std::format("{} {}{}", base::diagnostic::FormatCount(count), noun,
                     count == 1 ? "" : "s");
}

// The number of prims `table` holds.
template <typename Record, typename Id>
std::size_t CountHeld(const memory::IdTable<Record, Id>& table) {
  std::size_t count = 0;
  table.ForEach([&count](Id /*id*/, const Record& /*held*/) { ++count; });
  return count;
}

// Applies the ids of `changes` to `state`, kind by kind, each against its id
// count. This is step 2 of a check. It stops at the first id that does not
// apply.
Checked ApplyAll(const contract::prim::ChangeSet& changes, State& state) {
  return Apply("prototype", changes.ids.prototypes, changes.prototypes,
               state.prototypes)
      .and_then([&] {
        return Apply("light", changes.ids.lights, changes.lights, state.lights);
      })
      .and_then([&] {
        return Apply("material", changes.ids.materials, changes.materials,
                     state.materials);
      })
      .and_then([&] {
        return Apply("camera", changes.ids.cameras, changes.cameras,
                     state.cameras);
      })
      .and_then([&] {
        return Apply("texture", changes.ids.textures, changes.textures,
                     state.textures);
      });
}

// Checks each of `views` with `check`, then records it in `table` under its
// id. The new record replaces the one that a prim updated whole had.
template <typename View, typename Record, typename Id, typename Check>
Checked CheckAndRecord(std::span<const View> views, const Check& check,
                       memory::IdTable<Record, Id>& table) {
  for (const View& view : views) {
    if (auto checked = check(view); !checked.has_value()) {
      return checked;
    }
    Record* UMBRA_NULLABLE const held = table.Find(view.id);
    if (held == nullptr) {
      return Inconsistent(std::format("{}: not held once applied",
                                      std::to_underlying(view.id)));
    }
    *held = RecordOf(view);
  }
  return {};
}

// Checks the views of `changes`, added and updated, with `check`, and
// records them in `table`. A texture is never updated.
template <typename View, typename Id, typename Record, typename Check>
Checked CheckKind(const contract::prim::Changes<View, Id>& changes,
                  const Check& check, memory::IdTable<Record, Id>& table) {
  if constexpr (std::is_same_v<View, contract::prim::Texture>) {
    if (!changes.updated.empty()) {
      return Inconsistent(
          std::format("texture {}: updated, and a texture is never updated",
                      std::to_underlying(changes.updated.front().id)));
    }
  }
  return CheckAndRecord(changes.added, check, table).and_then([&] {
    return CheckAndRecord(changes.updated, check, table);
  });
}

// The record of `prototype` in `state`, which holds it once the ids are
// applied. A prototype added gets a fresh record. Fails only when the ids
// were not applied, which would be a fault of this file.
std::expected<PrototypeRecord*, Error> RecordFor(
    const contract::prim::Prototype& prototype, State& state) {
  PrototypeRecord* record = state.prototypes.Find(prototype.id);
  if (record == nullptr) {
    return std::unexpected(Error(
        ErrorCode::kInternal,
        std::format("{}: not held once applied", PrototypeName(prototype))));
  }
  return record;
}

// Checks the prototypes of `changes`, and records them in `state`. A
// prototype added is checked whole. A prototype updated is checked against
// its record. The update then changes only the members that its flags name.
Checked CheckPrototypes(const contract::prim::PrototypeChanges& changes,
                        State& state) {
  for (const contract::prim::Prototype& prototype : changes.added) {
    auto record = CheckPrototype(prototype, state.materials).and_then([&] {
      return RecordFor(prototype, state);
    });
    if (!record.has_value()) {
      return std::unexpected(std::move(record.error()));
    }
    Record(prototype, contract::prim::kEveryChange, **record);
  }
  for (const contract::prim::UpdatedPrototype& updated : changes.updated) {
    auto held = RecordFor(updated.prototype, state);
    if (!held.has_value()) {
      return std::unexpected(std::move(held.error()));
    }
    if (auto checked = CheckUpdate(updated, **held, state.materials);
        !checked.has_value()) {
      return checked;
    }
    Record(updated.prototype, updated.changes, **held);
  }
  return {};
}

// Checks that `prototype`, held as `key`, reads only materials of
// `materials`.
Checked CheckReadsHeld(const PrototypeRecord& prototype,
                       contract::prim::PrototypeId key,
                       const Materials& materials) {
  for (const contract::prim::MaterialId material : prototype.materials) {
    if (!materials.Contains(material)) {
      return Inconsistent(
          std::format("prototype {} ({}): reads material {}, "
                      "not held",
                      std::to_underlying(key), prototype.path,
                      std::to_underlying(material)));
    }
  }
  return {};
}

// Checks that `light`, held as `key`, is guided only by portals of `lights`.
Checked CheckPortalsHeld(const LightRecord& light, contract::prim::LightId key,
                         const Lights& lights) {
  for (const contract::prim::LightId portal : light.portals) {
    const LightRecord* held = lights.Find(portal);
    if (held == nullptr || held->shape != kPortalShape) {
      return Inconsistent(std::format(
          "light {} ({}): its portal {} is not a portal held",
          std::to_underlying(key), light.path, std::to_underlying(portal)));
    }
  }
  return {};
}

// Checks that the dome lights `state` holds are guided only by portals it
// holds. A removed portal must not guide a kept dome light.
Checked CheckHeldPortals(const State& state) {
  Checked checked;
  state.lights.ForEach(
      [&](contract::prim::LightId key, const LightRecord& light) {
        checked = checked.and_then(
            [&] { return CheckPortalsHeld(light, key, state.lights); });
      });
  return checked;
}

// Checks that the prototypes `state` holds read only materials it holds. A
// kept prototype must not read a removed material.
Checked CheckHeldReferences(const State& state) {
  Checked checked;
  state.prototypes.ForEach(
      [&](contract::prim::PrototypeId key, const PrototypeRecord& held) {
        checked = checked.and_then(
            [&] { return CheckReadsHeld(held, key, state.materials); });
      });
  return checked;
}

// Checks the content of every view of `changes`, and records it. This is
// steps 3 and 4 of a check. `state` holds the ids once they are applied.
// Kinds are checked in the order their references point. What a view
// refers to is thus recorded before the view.
Checked CheckAll(const contract::prim::ChangeSet& changes, State& state) {
  return CheckKind(changes.textures, CheckTexture, state.textures)
      .and_then([&] {
        return CheckKind(changes.cameras, CheckCamera, state.cameras);
      })
      .and_then([&] {
        return CheckKind(
            changes.materials,
            [&](const contract::prim::MaterialNetwork& material) {
              return CheckMaterial(material, state.textures);
            },
            state.materials);
      })
      .and_then([&] {
        return CheckKind(
            changes.lights,
            [&](const contract::prim::Light& light) {
              return CheckLight(light, state.textures);
            },
            state.lights);
      })
      .and_then([&] { return CheckPrototypes(changes.prototypes, state); })
      .and_then([&] { return CheckHeldReferences(state); })
      .and_then([&] { return CheckHeldPortals(state); });
}

// "12 prototypes (2.1M instances, 1.24M triangles, 2 emissive), 14 lights,
// 57 materials, 1 camera, 210 textures".
std::string DescribeAdded(const contract::prim::ChangeSet& changes) {
  std::size_t instances = 0;
  std::size_t triangles = 0;
  std::size_t emissive = 0;
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    instances += prototype.instances.size();
    triangles += prototype.triangles.size();
    emissive += prototype.emission.has_value() ? 1U : 0U;
  }
  return std::format("{} ({}, {}, {} emissive), {}, {}, {}, {}",
                     Counted(changes.prototypes.added.size(), "prototype"),
                     Counted(instances, "instance"),
                     Counted(triangles, "triangle"),
                     base::diagnostic::FormatCount(emissive),
                     Counted(changes.lights.added.size(), "light"),
                     Counted(changes.materials.added.size(), "material"),
                     Counted(changes.cameras.added.size(), "camera"),
                     Counted(changes.textures.added.size(), "texture"));
}

// The number of prims `changes` updates, of every kind.
std::size_t CountUpdated(const contract::prim::ChangeSet& changes) {
  return changes.prototypes.updated.size() + changes.lights.updated.size() +
         changes.materials.updated.size() + changes.cameras.updated.size() +
         changes.textures.updated.size();
}

// The number of prims `changes` removes, of every kind.
std::size_t CountRemoved(const contract::prim::ChangeSet& changes) {
  return changes.prototypes.removed.size() + changes.lights.removed.size() +
         changes.materials.removed.size() + changes.cameras.removed.size() +
         changes.textures.removed.size();
}

// Logs at trace level each prim `changes` adds, by kind, id and path. A
// texture is logged by its file and color space.
void TraceAdded(const contract::prim::ChangeSet& changes) {
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    UMBRA_LOG_TRACE(kDevice, "added prototype {} ({})",
                    std::to_underlying(prototype.id), prototype.path);
  }
  for (const contract::prim::Light& light : changes.lights.added) {
    UMBRA_LOG_TRACE(kDevice, "added light {} ({})",
                    std::to_underlying(light.id), light.path);
  }
  for (const contract::prim::MaterialNetwork& material :
       changes.materials.added) {
    UMBRA_LOG_TRACE(kDevice, "added material {} ({})",
                    std::to_underlying(material.id), material.path);
  }
  for (const contract::prim::Camera& camera : changes.cameras.added) {
    UMBRA_LOG_TRACE(kDevice, "added camera {} ({})",
                    std::to_underlying(camera.id), camera.path);
  }
  for (const contract::prim::Texture& texture : changes.textures.added) {
    UMBRA_LOG_TRACE(kDevice, "added texture {} ({}, {})",
                    std::to_underlying(texture.id), texture.file,
                    texture.color_space);
  }
}

// Logs at debug level each prim of one kind `changes` updates, with its
// path.
template <typename View, typename Id>
void LogUpdated(const contract::prim::Changes<View, Id>& changes) {
  for (const View& view : changes.updated) {
    UMBRA_LOG_DEBUG(kDevice, "change set check: updated {} {} ({})",
                    KindName<View>(), std::to_underlying(view.id), view.path);
  }
}

// The name of a record in the debug log: its file for a texture, and its
// path otherwise.
std::string_view NameOf(const TextureRecord& record) { return record.file; }
// See the overload above.
template <typename Record>
std::string_view NameOf(const Record& record) {
  return record.path;
}

// Logs at debug level each prim of one kind `changes` removes, with the
// path that `held` has for it.
template <typename Id, typename Record>
void LogRemoved(std::string_view kind, std::span<const Id> removed,
                const memory::IdTable<Record, Id>& held) {
  for (const Id removed_id : removed) {
    const Record* const record = held.Find(removed_id);
    UMBRA_LOG_DEBUG(kDevice, "change set check: removed {} {} ({})", kind,
                    std::to_underlying(removed_id),
                    record == nullptr ? std::string_view() : NameOf(*record));
  }
}

// Logs at debug level each prim `changes` updates or removes. `held` is the
// state before the change set.
void LogChanges(const contract::prim::ChangeSet& changes, const State& held) {
  for (const contract::prim::UpdatedPrototype& updated :
       changes.prototypes.updated) {
    UMBRA_LOG_DEBUG(kDevice, "change set check: updated prototype {} ({}): {}",
                    std::to_underlying(updated.prototype.id),
                    updated.prototype.path, FlagNames(updated.changes));
  }
  LogUpdated(changes.lights);
  LogUpdated(changes.materials);
  LogUpdated(changes.cameras);
  LogRemoved("prototype", changes.prototypes.removed, held.prototypes);
  LogRemoved("light", changes.lights.removed, held.lights);
  LogRemoved("material", changes.materials.removed, held.materials);
  LogRemoved("camera", changes.cameras.removed, held.cameras);
  LogRemoved("texture", changes.textures.removed, held.textures);
}

}  // namespace

ChangeSetCheck::ChangeSetCheck() : state_(std::make_unique<State>()) {}

ChangeSetCheck::~ChangeSetCheck() = default;

std::expected<void, Error> ChangeSetCheck::Check(
    const contract::prim::ChangeSet& changes) {
  // Step 1: log the change set, removals by the paths held before.
  checked_ += base::quantity::Count<ChangeSetTag>(1);
  UMBRA_LOG_DEBUG(kDevice,
                  "change set check: change set {}: {} added, {} updated, {} "
                  "removed",
                  checked_, DescribeAdded(changes), CountUpdated(changes),
                  CountRemoved(changes));
  TraceAdded(changes);
  LogChanges(changes, *state_);
  // Steps 2 to 4 run on a copy, so that a failure leaves state_ as it was.
  auto state = std::make_unique<State>(*state_);
  if (auto checked = ApplyAll(changes, *state).and_then([&] {
        return CheckAll(changes, *state);
      });
      !checked.has_value()) {
    return checked;
  }
  // Step 5: the change set is consistent. Keep what it applied.
  state_ = std::move(state);
  UMBRA_LOG_DEBUG(
      kDevice,
      "change set check: change set {} is consistent; it holds {}, {}, {}, {}, "
      "{} (state {:016x})",
      checked_, Counted(CountHeld(state_->prototypes), "prototype"),
      Counted(CountHeld(state_->lights), "light"),
      Counted(CountHeld(state_->materials), "material"),
      Counted(CountHeld(state_->cameras), "camera"),
      Counted(CountHeld(state_->textures), "texture"), HeldDigest());
  return {};
}

std::uint64_t ChangeSetCheck::HeldDigest() const {
  return StateDigest(*state_);
}

}  // namespace umbra::device::validation
