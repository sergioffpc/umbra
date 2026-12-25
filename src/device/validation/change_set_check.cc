// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check goes through one change set.
// include/umbra/device/validation/change_set_check.h explains what it looks
// for, and why.
//
// The check works on a copy of its state, the record of every prim held
// (src/device/validation/check_state.h). If any rule is broken, it throws the
// copy away, and it is as if the change set had never come. If every rule
// holds, the copy becomes the state. Its five steps:
//
// 1. Log what the change set holds:
//    a. a summary, at debug level;
//    b. each prim added, at trace level;
//    c. each prim updated or removed, at debug level. A change set gives only
//       the id of a prim that it removes. So the log takes the name of the prim
//       from the state, before the prim leaves it.
// 2. Copy the state, and apply the ids of every kind to the copy. Apply first
//    takes out the prims removed, then looks for the prims updated, and then
//    makes an empty record for each prim added
//    (include/umbra/device/memory/id_table.h). It also makes sure that no prim
//    is held under an id past the number of ids of its kind. Ids come before
//    everything else, because a prim may refer to another that the same change
//    set adds.
// 3. Check the values of each prim added or updated, and fill in its record.
//    The kinds go in the order below. A kind that reads another comes after it:
//    a. textures, which read nothing;
//    b. cameras, which read nothing either;
//    c. materials and then lights, which read textures;
//    d. prototypes, which read materials. An updated prototype is checked
//       against its record too.
// 4. Check again the prims that the change set may have left without something
//    they need. A prototype that the change set does not mention may read a
//    material that it removes. In the same way, a material or a light may read
//    a texture that it removes, and a dome light may name a portal that it
//    removes. So this step goes through every prototype, material and light
//    held.
// 5. Make the copy the state. Log how many prims of each kind it holds, and its
//    digest.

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
#include <variant>

#include "check_digest.h"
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
using internal::Reference;
using internal::State;
using internal::StateDigest;
using internal::TextureRecord;
using internal::Textures;

// Puts `error` in words: an id of a prim of `kind` that does not apply. `count`
// is the number of ids of that kind.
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

// Applies the ids of `changes` to `table`, the records of one kind of prim.
// Then it drops the room that the table has for ids past `count`, the number of
// ids of the kind. Fails in these cases:
//
// - an id is not below `count`;
// - an id is removed or updated that `table` does not hold;
// - an id is updated twice;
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

// Applies the ids of `changes` to `state`, kind by kind. This is step 2 of a
// check. It stops at the first id that does not apply.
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

// The record of `prototype` in `state`, where step 2 of a check has put it. The
// record of a prototype added is still empty. Fails only when step 2 did not
// run, which would be a mistake of this file.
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

// Checks the prototypes of `changes`, and records them in `state`. A prototype
// added is checked and recorded whole. A prototype updated is checked against
// its record, and only the members that its flags name are recorded.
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

// Checks that each light that `light` names as a portal is held in `lights`,
// and has the shape of a portal. `light` is held as `key`. Only a dome light
// names portals (include/umbra/contract/prim/light.h).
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

// Checks the portals of every dome light that `state` holds, those that the
// change set does not mention included. This is part of step 4 of a check.
Checked CheckHeldPortals(const State& state) {
  Checked checked;
  state.lights.ForEach(
      [&](contract::prim::LightId key, const LightRecord& light) {
        checked = checked.and_then(
            [&] { return CheckPortalsHeld(light, key, state.lights); });
      });
  return checked;
}

// Checks the materials of every prototype that `state` holds, those that the
// change set does not mention included. This is part of step 4 of a check.
Checked CheckHeldMaterials(const State& state) {
  Checked checked;
  state.prototypes.ForEach(
      [&](contract::prim::PrototypeId key, const PrototypeRecord& held) {
        checked = checked.and_then(
            [&] { return CheckReadsHeld(held, key, state.materials); });
      });
  return checked;
}

// Checks that `reader`, a material or a light, reads only textures of
// `textures`. `name` is the reader's kind and id, such as "material 0". The ids
// of the textures are among those that the digest of the reader met.
template <typename Record>
Checked CheckTexturesHeld(const Record& reader, std::string_view name,
                          const Textures& textures) {
  for (const Reference& reference : reader.digest.references) {
    const auto* const texture =
        std::get_if<contract::prim::TextureId>(&reference);
    if (texture != nullptr && !textures.Contains(*texture)) {
      return Inconsistent(std::format("{} ({}): reads texture {}, not held",
                                      name, reader.path,
                                      std::to_underlying(*texture)));
    }
  }
  return {};
}

// Checks the textures of every material or light of `readers`, those that the
// change set does not mention included. `kind` is "material" or "light". This
// is part of step 4 of a check.
template <typename Record, typename Id>
Checked CheckHeldTextures(std::string_view kind,
                          const memory::IdTable<Record, Id>& readers,
                          const Textures& textures) {
  Checked checked;
  readers.ForEach([&](Id key, const Record& held) {
    checked = checked.and_then([&] {
      return CheckTexturesHeld(
          held, std::format("{} {}", kind, std::to_underlying(key)), textures);
    });
  });
  return checked;
}

// Checks the values of every prim that `changes` gives, and records them in
// `state`, to which the ids are already applied. These are steps 3 and 4 of a
// check.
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
      .and_then([&] { return CheckHeldMaterials(state); })
      .and_then([&] {
        return CheckHeldTextures("material", state.materials, state.textures);
      })
      .and_then([&] {
        return CheckHeldTextures("light", state.lights, state.textures);
      })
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
