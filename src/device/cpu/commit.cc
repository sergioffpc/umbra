// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device commits a change set into what it holds. See
// src/device/cpu/commit.h for what a commit does and why.
//
// How Commit applies a change set, stopping at the first error:
//
// 1. It logs the BVHs of the prototypes removed, while it still holds them.
// 2. It applies the ids of every kind to its tables (device::ApplyIds):
//    removes the ids removed, checks the ids updated, and makes a fresh
//    value for each id added.
// 3. It copies each prototype added, and applies each update to its copy,
//    planning to keep, refit or rebuild its BVH as device::PlanAccelUpdate
//    decides: each prototype in parallel on the arena, so each copy is
//    allocated on the node.
// 4. It copies each light added or updated, whole, then the cameras,
//    material networks and textures, whole.
// 5. It builds, refits or rebuilds the BVH of each prototype as planned,
//    in parallel on the arena, then builds the BVH of each light's shape.
// 6. It rebuilds the top level from every prototype's and shaped light's
//    instances, each placement with the prototype's materials.
// 7. It resolves the base color of every material network held, and takes
//    every light's color, by id (include/umbra/device/base_color.h).
// 8. It counts what it copied and built, and logs it at trace.
//
// The copies all come before the builds, so that the commit's figures time
// the BVHs apart from the copies, which run in parallel too.

#include "commit.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <embree4/rtcore_device.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "bvh.h"
#include "commit_log.h"
#include "copies.h"
#include "held.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/accel_update.h"
#include "umbra/device/base_color.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/direct_light.h"
#include "umbra/device/id_table.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/light_tables.h"
#include "umbra/device/render_data.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The names of the prims of each kind in messages.
constexpr std::string_view kPrototype = "prototype";
constexpr std::string_view kLight = "light";
constexpr std::string_view kCamera = "camera";
constexpr std::string_view kMaterial = "material";
constexpr std::string_view kTexture = "texture";

// The element of `values` at `index`, checked: the hardened span aborts
// when it is out of range.
template <typename T>
const T& ElementAt(std::span<const T> values, std::size_t index) {
  return values.subspan(index, 1).front();
}

// Why an id does not apply, after its kind and its id.
std::string_view ReasonOf(device::IdFault fault) {
  switch (fault) {
    case device::IdFault::kOutOfRange:
      return "is not below the number of their ids";
    case device::IdFault::kRemovedNotHeld:
      return "is removed, but not held";
    case device::IdFault::kUpdatedNotHeld:
      return "is updated, but not held";
    case device::IdFault::kUpdatedTwice:
      return "is updated twice";
    case device::IdFault::kAddedHeld:
      return "is added, but already held";
    case device::IdFault::kHeldOutOfRange:
      return "is held, but not below the number of their ids";
  }
  return "does not apply";
}

// Applies the ids of `changes` to `table`, of `count` ids of the prims
// `kind`. Fails with kInternal, naming the kind, the id and why, when an id
// does not apply.
template <typename Changes, typename T, typename Id>
Status ApplyKind(std::string_view kind, std::uint32_t count,
                 const Changes& changes, device::IdTable<T, Id>& table) {
  return device::ApplyIds(changes, count, table)
      .transform_error([&](const device::IdError& error) {
        return Error(
            ErrorCode::kInternal,
            std::format("{} {} {}", kind, error.id, ReasonOf(error.fault)));
      });
}

// Applies the ids of `changes` to every table of `held`.
Status ApplyAllIds(Held& held, const device::ChangeSet& changes) {
  return ApplyKind(kPrototype, changes.ids.prototypes, changes.prototypes,
                   held.prototypes)
      .and_then([&] {
        return ApplyKind(kLight, changes.ids.lights, changes.lights,
                         held.lights);
      })
      .and_then([&] {
        return ApplyKind(kCamera, changes.ids.cameras, changes.cameras,
                         held.cameras);
      })
      .and_then([&] {
        return ApplyKind(kMaterial, changes.ids.materials, changes.materials,
                         held.materials);
      })
      .and_then([&] {
        return ApplyKind(kTexture, changes.ids.textures, changes.textures,
                         held.textures);
      });
}

// What `table`, of the prims `kind`, holds under `key`, which the ids
// applied hold. Fails with kInternal when it holds nothing there, which
// ApplyIds rules out.
template <typename T, typename Id>
std::expected<T*, Error> HeldIn(device::IdTable<T, Id>& table, Id key,
                                std::string_view kind) {
  T* UMBRA_NULLABLE const held = table.Find(key);
  if (held == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{} {} is not held", kind, std::to_underlying(key))));
  }
  return held;
}

// Builds `record`'s BVH anew, as `event` says why: none when it builds it
// for the first time.
Status Rebuild(PrototypeRecord& record, RTCDevice device,
               std::optional<device::AccelUpdate> event) {
  auto bvh = BuildPrototype(device, record.copy.view, record.kind);
  if (!bvh.has_value()) {
    return std::unexpected(std::move(bvh.error()));
  }
  record.bvh = *std::move(bvh);
  record.refits = 0;
  record.event = event;
  return {};
}

// `record`'s BVH, as it was built or last refitted, before an update.
device::HeldAccel HeldOf(const PrototypeRecord& record) {
  return {
      .kind = record.kind == BvhKind::kRefittable
                  ? device::AccelKind::kRefittable
                  : device::AccelKind::kStatic,
      .points = device::AccelPointsOf(record.copy.view),
      .refits = record.refits,
  };
}

// Applies `updated` to `record`'s copy, and plans in its event what to do
// with its BVH, as device::PlanAccelUpdate decides from what the BVH was
// built from. Returns the bytes it copied.
std::uint64_t CopyUpdate(PrototypeRecord& record,
                         const device::UpdatedPrototype& updated) {
  // What the BVH was built from, read before the copy changes.
  const device::HeldAccel held = HeldOf(record);
  const std::uint64_t copied = UpdatePrototype(updated, record.copy);
  record.event = device::PlanAccelUpdate(
      held, updated.changes, device::AccelPointsOf(record.copy.view));
  return copied;
}

// Builds, keeps, refits or rebuilds `record`'s BVH from its copy, as its
// event plans: builds it when it has none, as for a prototype added.
Status BuildPlanned(PrototypeRecord& record, RTCDevice device) {
  if (!record.event.has_value()) {
    return Rebuild(record, device, std::nullopt);
  }
  const device::AccelUpdate event = *record.event;
  switch (event) {
    case device::AccelUpdate::kKeep:
      return {};
    case device::AccelUpdate::kRefit:
      ++record.refits;
      return RefitPrototype(device, record.bvh, record.copy.view);
    case device::AccelUpdate::kRebuildToRefit:
      // Its points changed while it was built for tracing alone: it is
      // rebuilt to be refitted at their next change.
      record.kind = BvhKind::kRefittable;
      return Rebuild(record, device, event);
    case device::AccelUpdate::kRebuildTopology:
    case device::AccelUpdate::kRebuildPoints:
    case device::AccelUpdate::kRebuildAfterRefits:
      break;
  }
  return Rebuild(record, device, event);
}

// The first error of `statuses`, if any.
Status FirstError(std::span<const Status> statuses) {
  const auto failed = std::ranges::find_if(
      statuses, [](const Status& status) { return !status.has_value(); });
  return failed == statuses.end() ? Status() : *failed;
}

// The id of a prototype, added or updated.
struct PrototypeIdOf {
  device::PrototypeId operator()(const device::Prototype& prototype) const {
    return prototype.id;
  }
  device::PrototypeId operator()(
      const device::UpdatedPrototype& updated) const {
    return updated.prototype.id;
  }
};

// Has `run`, callable as Status(PrototypeRecord&, std::size_t index), run
// on the record each of `prototypes`, added or updated, is held in, by
// index, in parallel on the arena. Returns the first failure.
template <typename Prototypes, typename Run>
Status ForEachRecord(Held& held, const Prototypes& prototypes, const Run& run) {
  // One status per prototype, each written by its own task: no lock.
  std::vector<Status> statuses(prototypes.size());
  tbb::parallel_for(std::size_t{0}, prototypes.size(), [&](std::size_t index) {
    statuses.at(index) =
        HeldIn(held.prototypes, PrototypeIdOf()(ElementAt(prototypes, index)),
               kPrototype)
            .and_then(
                [&](PrototypeRecord* record) { return run(*record, index); });
  });
  return FirstError(statuses);
}

// Copies the prototypes added and updated into the records their ids
// applied hold, planning what to do with each BVH, in parallel on the
// arena, and counts the bytes copied into `copied`.
Status CopyPrototypes(Held& held, const device::PrototypeChanges& changes,
                      std::uint64_t& copied) {
  std::atomic<std::uint64_t> bytes{0};
  const auto count = [&bytes](std::uint64_t more) {
    bytes.fetch_add(more, std::memory_order_relaxed);
  };
  auto done =
      ForEachRecord(
          held, changes.added,
          [&](PrototypeRecord& record, std::size_t index) -> Status {
            count(CopyPrototype(ElementAt(changes.added, index), record.copy));
            record.event = std::nullopt;
            return {};
          })
          .and_then([&] {
            return ForEachRecord(
                held, changes.updated,
                [&](PrototypeRecord& record, std::size_t index) -> Status {
                  count(CopyUpdate(record, ElementAt(changes.updated, index)));
                  return {};
                });
          });
  copied += bytes.load(std::memory_order_relaxed);
  return done;
}

// Builds, refits or rebuilds the BVH of each prototype added and updated,
// as CopyPrototypes planned, in parallel on the arena.
Status BuildPrototypes(Held& held, const device::PrototypeChanges& changes,
                       RTCDevice device) {
  const auto build = [device](PrototypeRecord& record, std::size_t /*index*/) {
    return BuildPlanned(record, device);
  };
  return ForEachRecord(held, changes.added, build).and_then([&] {
    return ForEachRecord(held, changes.updated, build);
  });
}

// Copies each of `lights`, added or updated, whole, into a fresh record
// its id applied holds, one after another, and counts the bytes copied
// into `copied`. Its BVH is built later, by BuildLights.
Status CopyLights(Held& held, std::span<const device::Light> lights,
                  std::uint64_t& copied) {
  for (const device::Light& light : lights) {
    if (auto done = HeldIn(held.lights, light.id, kLight)
                        .transform([&](LightRecord* record) {
                          // A fresh record: the old BVH, which reads the
                          // old shape, goes first.
                          *record = LightRecord();
                          record->copy.view =
                              CopyOf(light, record->copy.storage);
                          record->shape = device::ShapeOf(light.shape);
                          copied += record->copy.storage.bytes();
                        });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Builds the BVH of `record`'s shape, if it has one.
Status BuildShape(LightRecord& record, RTCDevice device) {
  if (!record.shape.has_value()) {
    return {};
  }
  auto bvh = BuildLight(device, *record.shape);
  if (!bvh.has_value()) {
    return std::unexpected(std::move(bvh.error()));
  }
  record.bvh = *std::move(bvh);
  return {};
}

// Builds the BVH of the shape of each of `lights` that has one, from the
// record CopyLights copied it into, one after another.
Status BuildLights(Held& held, std::span<const device::Light> lights,
                   RTCDevice device) {
  for (const device::Light& light : lights) {
    if (auto done = HeldIn(held.lights, light.id, kLight)
                        .and_then([&](LightRecord* record) {
                          return BuildShape(*record, device);
                        });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Copies `view` into what `table`, of the prims `kind`, holds under its id,
// whole, adding the bytes copied to `copied`.
template <typename View, typename Id>
Status CommitCopy(device::IdTable<Copy<View>, Id>& table, const View& view,
                  std::string_view kind, std::uint64_t& copied) {
  return HeldIn(table, view.id, kind).transform([&](Copy<View>* copy) {
    *copy = Copy<View>();
    copy->view = CopyOf(view, copy->storage);
    copied += copy->storage.bytes();
  });
}

// Copies each of `views` into what `table`, of the prims `kind`, holds
// under its id, whole, counting the bytes copied into `copied`.
template <typename View, typename Id>
Status CommitEachCopy(device::IdTable<Copy<View>, Id>& table,
                      std::span<const View> views, std::string_view kind,
                      std::uint64_t& copied) {
  for (const View& view : views) {
    if (auto done = CommitCopy(table, view, kind, copied); !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Copies the prims of one kind added and updated, whole, counting the
// bytes copied into `copied`.
template <typename View, typename Id>
Status CommitCopies(device::IdTable<Copy<View>, Id>& table,
                    const device::Changes<View, Id>& changes,
                    std::string_view kind, std::uint64_t& copied) {
  return CommitEachCopy(table, changes.added, kind, copied).and_then([&] {
    return CommitEachCopy(table, changes.updated, kind, copied);
  });
}

// Places every instance of `record`, of the prim `prim` of `kind`, in
// `top`, numbering them in the order of its instances.
template <typename Record>
void PlaceInstances(const Record& record, HitKind kind, std::uint32_t prim,
                    TopLevel& top) {
  Placement placement{
      .kind = kind,
      .id = prim,
      .instance = 0,
      .materials = {},
      .triangle_materials = {},
  };
  // A prototype's hits name the material of their triangle.
  if constexpr (std::is_same_v<Record, PrototypeRecord>) {
    placement.materials = record.copy.view.materials;
    placement.triangle_materials = record.copy.view.triangle_materials;
  }
  for (const device::Instance& placed : record.copy.view.instances) {
    top.Add(record.bvh, placed, placement);
    ++placement.instance;
  }
}

// Places every instance of the records of `table` in `top`.
template <typename Record, typename Id>
void PlaceAll(const device::IdTable<Record, Id>& table, HitKind kind,
              TopLevel& top) {
  table.ForEach([&](Id prim, const Record& record) {
    PlaceInstances(record, kind, std::to_underlying(prim), top);
  });
}

// Resolves the base color of every material network held, takes the color
// of every light held, each by its id, and lays out the tables of what the
// lights emit, for the renders to look up.
void ResolveColors(Held& held) {
  held.base_colors.assign(held.materials.size(),
                          Imath::V3f(device::kFallbackBaseColor));
  held.materials.ForEach([&](device::MaterialId key,
                             const Copy<device::MaterialNetwork>& material) {
    held.base_colors.at(std::to_underlying(key)) =
        device::BaseColorOf(material.view);
  });
  held.light_colors.assign(held.lights.size(), Imath::V3f(0.0F));
  held.lights.ForEach([&](device::LightId key, const LightRecord& light) {
    const std::array<float, 3>& rgb = light.copy.view.color.rgb;
    held.light_colors.at(std::to_underlying(key)) =
        Imath::V3f(rgb.at(0), rgb.at(1), rgb.at(2));
  });
  device::ResetTables(held.light_tables,
                      static_cast<std::uint32_t>(held.lights.size()));
  held.lights.ForEach([&](device::LightId key, const LightRecord& light) {
    device::AddToTables(key, device::HeldEmissionOf(light.copy.view),
                        held.light_tables);
  });
}

// Builds a new top level of every instance of every prototype and shaped
// light held, and replaces the old one with it and its placements.
Status RebuildTopLevel(Held& held, RTCDevice device) {
  TopLevel top(device);
  PlaceAll(held.prototypes, HitKind::kPrototype, top);
  PlaceAll(held.lights, HitKind::kLight, top);
  auto built = std::move(top).Build();
  if (!built.has_value()) {
    return std::unexpected(std::move(built.error()));
  }
  held.top = std::move(built->first);
  held.placements = std::move(built->second);
  return {};
}

// The bottom-level BVHs of `prototypes`, added or updated, that the commit
// refitted and built: those it planned, of the prototypes with triangles.
template <typename Prototypes>
void CountBuilt(const Held& held, const Prototypes& prototypes,
                device::CommitFigures& figures) {
  for (const auto& prototype : prototypes) {
    const PrototypeRecord* const record =
        held.prototypes.Find(PrototypeIdOf()(prototype));
    if (record == nullptr || record->copy.view.triangles.empty()) {
      continue;
    }
    // No event is a prototype added, whose BVH was built.
    if (record->event == device::AccelUpdate::kRefit) {
      ++figures.structures_refit;
    } else if (record->event != device::AccelUpdate::kKeep) {
      ++figures.structures_rebuilt;
    }
  }
}

// The bottom-level BVHs `held` holds: one per prototype with triangles and
// one per light with a shape.
std::uint64_t CountStructures(const Held& held) {
  std::uint64_t structures = 0;
  held.prototypes.ForEach(
      [&](device::PrototypeId /*prim*/, const PrototypeRecord& record) {
        structures += record.copy.view.triangles.empty() ? 0 : 1;
      });
  held.lights.ForEach([&](device::LightId /*prim*/, const LightRecord& record) {
    structures += record.shape.has_value() ? 1 : 0;
  });
  return structures;
}

// Counts into `figures` what the commit of `changes` built in `held`: the
// BVHs refitted, rebuilt and kept, and the top level's instances.
void CountCommit(const Held& held, const device::ChangeSet& changes,
                 device::CommitFigures& figures) {
  CountBuilt(held, changes.prototypes.added, figures);
  CountBuilt(held, changes.prototypes.updated, figures);
  for (const std::span<const device::Light> lights :
       {changes.lights.added, changes.lights.updated}) {
    for (const device::Light& light : lights) {
      const LightRecord* const record = held.lights.Find(light.id);
      figures.structures_rebuilt +=
          record != nullptr && record->shape.has_value() ? 1 : 0;
    }
  }
  const std::uint64_t built =
      figures.structures_refit + figures.structures_rebuilt;
  const std::uint64_t structures = CountStructures(held);
  figures.structures_kept = structures > built ? structures - built : 0;
  figures.top_level_instances = held.placements.size();
}

// The bytes of the records of `table`, and of the copies they hold.
template <typename Record, typename Id, typename BytesOfRecord>
std::uint64_t TableBytes(const device::IdTable<Record, Id>& table,
                         const BytesOfRecord& bytes_of) {
  std::uint64_t bytes = 0;
  table.ForEach([&](Id /*prim*/, const Record& record) {
    bytes += sizeof(Record) + bytes_of(record);
  });
  return bytes;
}

// Applies the ids of `changes` to `held` and copies every prim they add
// and update, counting the bytes copied into `copied`.
Status CopyAll(Held& held, const device::ChangeSet& changes,
               std::uint64_t& copied) {
  return ApplyAllIds(held, changes)
      .and_then(
          [&] { return CopyPrototypes(held, changes.prototypes, copied); })
      .and_then([&] { return CopyLights(held, changes.lights.added, copied); })
      .and_then(
          [&] { return CopyLights(held, changes.lights.updated, copied); })
      .and_then([&] {
        return CommitCopies(held.cameras, changes.cameras, kCamera, copied);
      })
      .and_then([&] {
        return CommitCopies(held.materials, changes.materials, kMaterial,
                            copied);
      })
      .and_then([&] {
        return CommitCopies(held.textures, changes.textures, kTexture, copied);
      });
}

// Builds, refits or rebuilds the BVHs of the prototypes and lights of
// `changes`, as CopyAll planned them.
Status BuildAll(Held& held, const device::ChangeSet& changes,
                RTCDevice device) {
  return BuildPrototypes(held, changes.prototypes, device)
      .and_then([&] { return BuildLights(held, changes.lights.added, device); })
      .and_then(
          [&] { return BuildLights(held, changes.lights.updated, device); });
}

}  // namespace

Status Commit(Held& held, const device::ChangeSet& changes, RTCDevice device,
              std::string_view name, device::CommitFigures& figures) {
  using Clock = std::chrono::steady_clock;
  figures = {};
  LogDropped(name, held, changes.prototypes.removed);
  const Clock::time_point start = Clock::now();
  Clock::time_point built;
  if (auto done = CopyAll(held, changes, figures.copied_bytes)
                      .and_then([&] {
                        const Clock::time_point copied = Clock::now();
                        Status structures = BuildAll(held, changes, device);
                        built = Clock::now();
                        figures.structures_time = built - copied;
                        return structures;
                      })
                      .and_then([&] { return RebuildTopLevel(held, device); });
      !done.has_value()) {
    return done;
  }
  ResolveColors(held);
  const Clock::time_point end = Clock::now();
  figures.top_level_time = end - built;
  figures.SetTotalTime(end - start);
  CountCommit(held, changes, figures);
  LogCommit(name, held, changes);
  return {};
}

std::uint64_t HeldBytes(const Held& held) {
  const auto copy_bytes = [](const auto& record) {
    return record.copy.storage.bytes();
  };
  const auto storage_bytes = [](const auto& copy) {
    return copy.storage.bytes();
  };
  return TableBytes(held.prototypes,
                    [](const PrototypeRecord& record) {
                      return BytesOf(record.copy);
                    }) +
         TableBytes(held.lights, copy_bytes) +
         TableBytes(held.cameras, storage_bytes) +
         TableBytes(held.materials, storage_bytes) +
         TableBytes(held.textures, storage_bytes) +
         (held.placements.capacity() * sizeof(Placement)) +
         ((held.base_colors.capacity() + held.light_colors.capacity()) *
          sizeof(Imath::V3f)) +
         (held.light_tables.lights.capacity() * sizeof(device::LightEmission)) +
         (held.light_tables.instances.capacity() *
          sizeof(device::LightInstance)) +
         (held.light_tables.keys.capacity() * sizeof(Imath::M44f));
}

}  // namespace umbra::device::cpu::internal
