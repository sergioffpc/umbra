// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device commits a change set into what it holds.
// src/device/cpu/commit.h says what a commit does, and why.
//
// How Commit applies a change set. It stops at the first error.
//
// 1. It logs the BVHs of the prototypes removed, while it still holds them.
// 2. It applies the ids of every kind of prim to the device's tables
//    (memory::ApplyIds in include/umbra/device/memory/id_table.h).
//    a. It drops what it holds under each id removed.
//    b. It checks that it holds each id updated.
//    c. It makes a new, empty record for each id added.
//    When an id does not apply, the commit fails, with the message that a GPU
// device gives too (include/umbra/device/memory/held_prims.h).
// 3. It copies each prototype added, and what changed of each one updated. The
//    threads of the arena share this work, one prototype each at a time, so
//    each copy lies on the node. For each prototype updated, it decides what to
//    do with the BVH: keep it, refit it or rebuild it
//    (memory::PlanAccelUpdate). It decides here because the decision compares
//    the points before and after the copy.
// 4. It copies the lights, cameras, material networks and textures, each one
//    whole.
// 5. It builds, refits or rebuilds the BVH of each prototype, as step 3
//    decided, on the threads of the arena. Then it builds the BVH of each
//    light's shape.
// 6. It builds the TLAS over the instances of every prototype and of every
//    light that has a shape. It also makes the emitters, the table of the
//    lights that a path may choose from
//    (include/umbra/render/backend/light/emitter.h). How likely each one is
//    chosen depends on the size of the scene, which is known once the TLAS has
//    a box.
// 7. It fills two tables by id: the base color of every material network
//    (include/umbra/render/backend/material/base_color.h), and the color of
//    every light. A render then finds a color by its id alone.
// 8. It counts what it copied and built, and logs it at trace level.
//
// All the copies come before all the builds. So the commit can time the two
// apart, although each of them runs on many threads at once.

#include "commit.h"

#include <embree4/rtcore_device.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bvh.h"
#include "commit_log.h"
#include "copies.h"
#include "held.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/accel_update.h"
#include "umbra/device/memory/held_prims.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/material/base_color.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::Bytes;

using ::umbra::device::memory::PrimKind;

// Returns the element of `values` at `position`, checked. The hardened span
// aborts when `position` is out of range.
template <typename T>
const T& ElementAt(std::span<const T> values, std::size_t position) {
  return values.subspan(position, 1).front();
}

// Returns a kInternal error of `message`. A commit fails so when the render
// delegate and the device disagree on what the device holds.
Error InternalError(std::string message) {
  return {ErrorCode::kInternal, std::move(message)};
}

// Applies the ids of `changes`, of `count` ids of the prims `kind`, to
// `table`. It fails at the first id that does not apply, with the message a
// GPU device gives too (include/umbra/device/memory/held_prims.h).
template <typename Changes, typename T, typename Id>
Status ApplyKind(PrimKind kind, contract::prim::IdCount<Id> count,
                 const Changes& changes, memory::IdTable<T, Id>& table) {
  return memory::ApplyKindIds(changes, count, table, kind)
      .transform_error(InternalError);
}

// Applies the ids of `changes` to every table of `held`.
Status ApplyAllIds(Held& held, const contract::prim::ChangeSet& changes) {
  return ApplyKind(PrimKind::kPrototype, changes.ids.prototypes,
                   changes.prototypes, held.prototypes)
      .and_then([&] {
        return ApplyKind(PrimKind::kLight, changes.ids.lights, changes.lights,
                         held.lights);
      })
      .and_then([&] {
        return ApplyKind(PrimKind::kCamera, changes.ids.cameras,
                         changes.cameras, held.cameras);
      })
      .and_then([&] {
        return ApplyKind(PrimKind::kMaterial, changes.ids.materials,
                         changes.materials, held.materials);
      })
      .and_then([&] {
        return ApplyKind(PrimKind::kTexture, changes.ids.textures,
                         changes.textures, held.textures);
      });
}

// Returns what `table`, of the prims `kind`, holds under `key`. The ids
// applied hold `key`. It fails with kInternal when the table holds nothing
// there, which ApplyIds rules out.
template <typename T, typename Id>
std::expected<T*, Error> HeldValue(
    memory::IdTable<T, Id>& table UMBRA_LIFETIMEBOUND, Id key, PrimKind kind) {
  return memory::HeldIn(table, key, kind).transform_error(InternalError);
}

// Builds `record`'s BVH anew. `event` says why. It is none when the BVH is
// built for the first time.
Status Rebuild(PrototypeRecord& record, RTCDevice device,
               std::optional<memory::AccelUpdate> event) {
  auto bvh = BuildPrototype(device, record.copy.view, record.kind);
  if (!bvh.has_value()) {
    return std::unexpected(std::move(bvh.error()));
  }
  record.bvh = *std::move(bvh);
  record.refits = {};
  record.event = event;
  return {};
}

// Returns `record`'s BVH, as it was built or last refitted, before an
// update.
memory::HeldAccel HeldOf(const PrototypeRecord& record) {
  return {
      .kind = record.kind == BvhKind::kRefittable
                  ? memory::AccelKind::kRefittable
                  : memory::AccelKind::kStatic,
      .points = memory::AccelPointsOf(record.copy.view),
      .refits = record.refits,
  };
}

// Applies `updated` to `record`'s copy. It writes into the record's event what
// to do with its BVH, which memory::PlanAccelUpdate decides from the points
// that the BVH was built from and the new ones. Returns the bytes it copied.
Bytes CopyUpdate(PrototypeRecord& record,
                 const contract::prim::UpdatedPrototype& updated) {
  // What the BVH was built from, read before the copy changes.
  const memory::HeldAccel held = HeldOf(record);
  const Bytes copied = UpdatePrototype(updated, record.copy);
  record.event = memory::PlanAccelUpdate(
      held, updated.changes, memory::AccelPointsOf(record.copy.view));
  return copied;
}

// Builds, keeps, refits or rebuilds `record`'s BVH from its copy, as its
// event plans. It builds the BVH when the record has no event, as for a
// prototype added.
Status BuildPlanned(PrototypeRecord& record, RTCDevice device) {
  if (!record.event.has_value()) {
    return Rebuild(record, device, std::nullopt);
  }
  const memory::AccelUpdate event = *record.event;
  switch (event) {
    case memory::AccelUpdate::kKeep:
      return {};
    case memory::AccelUpdate::kRefit:
      record.refits += memory::RefitCount(1);
      return RefitPrototype(device, record.bvh, record.copy.view);
    case memory::AccelUpdate::kRebuildToRefit:
      // The points changed while the BVH was built for tracing alone. The
      // BVH is rebuilt to be refitted at their next change.
      record.kind = BvhKind::kRefittable;
      return Rebuild(record, device, event);
    case memory::AccelUpdate::kRebuildTopology:
    case memory::AccelUpdate::kRebuildPoints:
    case memory::AccelUpdate::kRebuildAfterRefits:
      break;
  }
  return Rebuild(record, device, event);
}

// Returns the first error of `statuses`, if any.
Status FirstError(std::span<const Status> statuses) {
  const auto failed = std::ranges::find_if(
      statuses, [](const Status& status) { return !status.has_value(); });
  return failed == statuses.end() ? Status() : *failed;
}

// The id of a prototype, added or updated.
struct PrototypeIdOf {
  contract::prim::PrototypeId operator()(
      const contract::prim::Prototype& prototype) const {
    return prototype.id;
  }
  contract::prim::PrototypeId operator()(
      const contract::prim::UpdatedPrototype& updated) const {
    return updated.prototype.id;
  }
};

// Runs `run` on the record of each of `prototypes`, added or updated, in
// parallel on the arena. `run` is callable as
// Status(PrototypeRecord&, std::size_t position), with the prototype's
// position in `prototypes`. Returns the first failure.
template <typename Prototypes, typename Run>
Status ForEachRecord(Held& held, const Prototypes& prototypes, const Run& run) {
  // One status per prototype, each written by its own task, so no lock.
  std::vector<Status> statuses(prototypes.size());
  tbb::parallel_for(
      std::size_t{0}, prototypes.size(), [&](std::size_t position) {
        statuses.at(position) =
            HeldValue(held.prototypes,
                      PrototypeIdOf()(ElementAt(prototypes, position)),
                      PrimKind::kPrototype)
                .and_then([&](PrototypeRecord* record) {
                  return run(*record, position);
                });
      });
  return FirstError(statuses);
}

// Copies the prototypes added and updated into the records their ids
// applied hold, in parallel on the arena. It plans what to do with each
// BVH. It counts the bytes copied into `copied`.
Status CopyPrototypes(Held& held,
                      const contract::prim::PrototypeChanges& changes,
                      Bytes& copied) {
  // The count the arena's threads add to at once, as a number of bytes.
  std::atomic<std::uint64_t> bytes{0};
  const auto count = [&bytes](Bytes more) {
    bytes.fetch_add(more.Value(), std::memory_order_relaxed);
  };
  auto done =
      ForEachRecord(
          held, changes.added,
          [&](PrototypeRecord& record, std::size_t position) -> Status {
            count(
                CopyPrototype(ElementAt(changes.added, position), record.copy));
            record.event = std::nullopt;
            return {};
          })
          .and_then([&] {
            return ForEachRecord(
                held, changes.updated,
                [&](PrototypeRecord& record, std::size_t position) -> Status {
                  count(
                      CopyUpdate(record, ElementAt(changes.updated, position)));
                  return {};
                });
          });
  copied += Bytes(bytes.load(std::memory_order_relaxed));
  return done;
}

// Builds, refits or rebuilds the BVH of each prototype added and updated,
// as CopyPrototypes planned, in parallel on the arena.
Status BuildPrototypes(Held& held,
                       const contract::prim::PrototypeChanges& changes,
                       RTCDevice device) {
  const auto build = [device](PrototypeRecord& record,
                              std::size_t /*position*/) {
    return BuildPlanned(record, device);
  };
  return ForEachRecord(held, changes.added, build).and_then([&] {
    return ForEachRecord(held, changes.updated, build);
  });
}

// Copies each of `lights`, added or updated, whole, one after another. Each
// goes into a fresh record that its id applied holds. It counts the bytes
// copied into `copied`. BuildLights builds the BVHs later.
Status CopyLights(Held& held, std::span<const contract::prim::Light> lights,
                  Bytes& copied) {
  for (const contract::prim::Light& light : lights) {
    if (auto done =
            HeldValue(held.lights, light.id, PrimKind::kLight)
                .transform([&](LightRecord* record) {
                  // A fresh record. The old BVH, which reads the
                  // old shape, goes first.
                  *record = LightRecord();
                  record->copy.view = CopyOf(light, record->copy.storage);
                  record->shape = render::backend::light::ShapeOf(light.shape);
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

// Builds the BVH of the shape of each of `lights` that has one, one after
// another. It reads the record CopyLights copied the light into.
Status BuildLights(Held& held, std::span<const contract::prim::Light> lights,
                   RTCDevice device) {
  for (const contract::prim::Light& light : lights) {
    if (auto done = HeldValue(held.lights, light.id, PrimKind::kLight)
                        .and_then([&](LightRecord* record) {
                          return BuildShape(*record, device);
                        });
        !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Copies `view`, whole, into what `table`, of the prims `kind`, holds under
// its id. It adds the bytes copied to `copied`.
template <typename View, typename Id>
Status CommitCopy(memory::IdTable<Copy<View>, Id>& table, const View& view,
                  PrimKind kind, Bytes& copied) {
  return HeldValue(table, view.id, kind).transform([&](Copy<View>* copy) {
    *copy = Copy<View>();
    copy->view = CopyOf(view, copy->storage);
    copied += copy->storage.bytes();
  });
}

// Copies each of `views`, whole, into what `table`, of the prims `kind`,
// holds under its id. It counts the bytes copied into `copied`.
template <typename View, typename Id>
Status CommitEachCopy(memory::IdTable<Copy<View>, Id>& table,
                      std::span<const View> views, PrimKind kind,
                      Bytes& copied) {
  for (const View& view : views) {
    if (auto done = CommitCopy(table, view, kind, copied); !done.has_value()) {
      return done;
    }
  }
  return {};
}

// Copies the prims of one kind added and updated, whole. It counts the
// bytes copied into `copied`.
template <typename View, typename Id>
Status CommitCopies(memory::IdTable<Copy<View>, Id>& table,
                    const contract::prim::Changes<View, Id>& changes,
                    PrimKind kind, Bytes& copied) {
  return CommitEachCopy(table, changes.added, kind, copied).and_then([&] {
    return CommitEachCopy(table, changes.updated, kind, copied);
  });
}

// Places every instance of every prototype of `prototypes` in `top`, in the
// order of its instances.
void PlacePrototypes(
    const memory::IdTable<PrototypeRecord, contract::prim::PrototypeId>&
        prototypes,
    Tlas& top) {
  prototypes.ForEach(
      [&](contract::prim::PrototypeId prim, const PrototypeRecord& record) {
        Placement placement{
            .prim = prim,
            .instance = {},
            // A prototype's hits name the material of their triangle.
            .materials = record.copy.view.materials,
            .triangle_materials = record.copy.view.triangle_materials,
            .emitter = {},
            .reach = {},
        };
        for (const auto& placed : record.copy.view.instances) {
          top.Add(record.bvh, placed, placement);
          ++placement.instance;
        }
      });
}

// Makes an emitter of each instance of every light of `lights`. Places in `top`
// every instance of every light that has a shape, in the order of its emitters.
// So a placement can name its emitter, and with it a ray that meets the light.
// FinishEmitters completes the emitters once the TLAS gives the size of the
// scene.
render::backend::light::EmitterArrays PlaceLights(
    const memory::IdTable<LightRecord, contract::prim::LightId>& lights,
    Tlas& top) {
  render::backend::light::EmitterArrays emitters;
  lights.ForEach([&](contract::prim::LightId prim, const LightRecord& record) {
    if (!record.shape.has_value()) {
      // A point, a distant light or a dome: an emitter that no ray meets.
      render::backend::light::AddEmitters(record.copy.view, emitters);
      return;
    }
    Placement placement{
        .prim = prim,
        .instance = {},
        .materials = {},
        .triangle_materials = {},
        .emitter = render::backend::light::EmitterIndex(
            static_cast<std::uint32_t>(emitters.emitters.size())),
        .reach = {},
    };
    render::backend::light::AddEmitters(record.copy.view, emitters);
    for (const auto& placed : record.copy.view.instances) {
      top.Add(record.bvh, placed, placement);
      ++placement.instance;
      ++placement.emitter;
    }
  });
  return emitters;
}

// Fills the tables by id that the renders look up. Each table covers the
// ids below the counts of `ids`.
//
// - The base color of every material network held. A material id that no
//   network holds gets the fallback material's color.
// - The color of every light held. A light id that no light holds gets
//   black.
void ResolveColors(Held& held, const contract::prim::IdCounts& ids) {
  held.base_colors = memory::ValuesById(
      held.materials, ids.materials, render::backend::material::kFallbackColor,
      [](const Copy<contract::prim::MaterialNetwork>& material) {
        return render::backend::material::BaseColorOf(material.view);
      });
  held.light_colors = memory::ValuesById(
      held.lights, ids.lights, base::colorimetry::Color(),
      [](const LightRecord& light) { return light.copy.view.color; });
}

// Builds a new TLAS over every instance of every prototype and of every light
// with a shape, and makes the emitters of every light. They replace the old
// ones.
Status RebuildTlas(Held& held, RTCDevice device) {
  Tlas top(device);
  PlacePrototypes(held.prototypes, top);
  render::backend::light::EmitterArrays emitters =
      PlaceLights(held.lights, top);
  auto built = std::move(top).Build();
  if (!built.has_value()) {
    return std::unexpected(std::move(built.error()));
  }
  held.top = std::move(built->first);
  held.placements = std::move(built->second);
  render::backend::light::FinishEmitters(
      emitters,
      render::backend::light::SphereAround(WorldBoundsOf(held.top.get())));
  held.emitters = std::move(emitters);
  return {};
}

// Counts into `figures` the BLASes of `prototypes`, added or updated, that
// the commit refitted and built. Those are the ones it planned, of the
// prototypes with triangles.
template <typename Prototypes>
void CountBuilt(const Held& held, const Prototypes& prototypes,
                contract::metric::CommitFigures& figures) {
  for (const auto& prototype : prototypes) {
    const PrototypeRecord* const record =
        held.prototypes.Find(PrototypeIdOf()(prototype));
    if (record == nullptr || record->copy.view.triangles.empty()) {
      continue;
    }
    // A record with no event is a prototype added, whose BVH was built.
    if (record->event == memory::AccelUpdate::kRefit) {
      figures.structures_refit += contract::metric::StructureCount(1);
    } else if (record->event != memory::AccelUpdate::kKeep) {
      figures.structures_rebuilt += contract::metric::StructureCount(1);
    }
  }
}

// Returns the number of BLASes `held` holds: one per prototype with
// triangles, and one per shaped light.
contract::metric::StructureCount CountStructures(const Held& held) {
  std::uint64_t structures = 0;
  held.prototypes.ForEach(
      [&](contract::prim::PrototypeId /*prim*/, const PrototypeRecord& record) {
        structures += record.copy.view.triangles.empty() ? 0 : 1;
      });
  held.lights.ForEach(
      [&](contract::prim::LightId /*prim*/, const LightRecord& record) {
        structures += record.shape.has_value() ? 1 : 0;
      });
  return contract::metric::StructureCount(structures);
}

// Counts into `figures` what the commit of `changes` built in `held`: the
// BVHs refitted, rebuilt and kept, and the TLAS's instances.
void CountCommit(const Held& held, const contract::prim::ChangeSet& changes,
                 contract::metric::CommitFigures& figures) {
  CountBuilt(held, changes.prototypes.added, figures);
  CountBuilt(held, changes.prototypes.updated, figures);
  for (const std::span<const contract::prim::Light> lights :
       {changes.lights.added, changes.lights.updated}) {
    for (const contract::prim::Light& light : lights) {
      const LightRecord* const record = held.lights.Find(light.id);
      figures.structures_rebuilt += contract::metric::StructureCount(
          record != nullptr && record->shape.has_value() ? 1U : 0U);
    }
  }
  const contract::metric::StructureCount built =
      figures.structures_refit + figures.structures_rebuilt;
  const contract::metric::StructureCount structures = CountStructures(held);
  figures.structures_kept = structures > built
                                ? structures - built
                                : contract::metric::StructureCount();
  figures.tlas_instances =
      contract::metric::TlasInstanceCount(held.placements.size());
}

// Returns the bytes of the records of `table`, and of the copies they hold.
template <typename Record, typename Id, typename BytesOfRecord>
Bytes TableBytes(const memory::IdTable<Record, Id>& table,
                 const BytesOfRecord& bytes_of) {
  Bytes bytes;
  table.ForEach([&](Id /*prim*/, const Record& record) {
    bytes += base::quantity::BytesOf<Record>(1) + bytes_of(record);
  });
  return bytes;
}

// Applies the ids of `changes` to `held`, and copies every prim they add
// and update. It counts the bytes copied into `copied`.
Status CopyAll(Held& held, const contract::prim::ChangeSet& changes,
               Bytes& copied) {
  return ApplyAllIds(held, changes)
      .and_then(
          [&] { return CopyPrototypes(held, changes.prototypes, copied); })
      .and_then([&] { return CopyLights(held, changes.lights.added, copied); })
      .and_then(
          [&] { return CopyLights(held, changes.lights.updated, copied); })
      .and_then([&] {
        return CommitCopies(held.cameras, changes.cameras, PrimKind::kCamera,
                            copied);
      })
      .and_then([&] {
        return CommitCopies(held.materials, changes.materials,
                            PrimKind::kMaterial, copied);
      })
      .and_then([&] {
        return CommitCopies(held.textures, changes.textures, PrimKind::kTexture,
                            copied);
      });
}

// Builds, refits or rebuilds the BVHs of the prototypes and lights of
// `changes`, as CopyAll planned them.
Status BuildAll(Held& held, const contract::prim::ChangeSet& changes,
                RTCDevice device) {
  return BuildPrototypes(held, changes.prototypes, device)
      .and_then([&] { return BuildLights(held, changes.lights.added, device); })
      .and_then(
          [&] { return BuildLights(held, changes.lights.updated, device); });
}

// Returns the bytes of `emitters`.
Bytes EmitterBytes(const render::backend::light::EmitterArrays& emitters) {
  return base::quantity::BytesOf<render::backend::light::Emitter>(
             emitters.emitters.capacity()) +
         base::quantity::BytesOf<render::backend::light::Placement>(
             emitters.placements.capacity()) +
         base::quantity::BytesOf<double>(emitters.powers.capacity()) +
         base::quantity::BytesOf<float>(emitters.cumulative.capacity());
}

// Adds the bytes of `prototypes` to `kinds`, each storage under its kind. The
// materials of a prototype are the indices of its material networks, as the
// host copies count them. Its record and its path count with its indices.
void AddPrototypeBytes(
    const memory::IdTable<PrototypeRecord, contract::prim::PrototypeId>&
        prototypes,
    contract::metric::HeldByKind& kinds) {
  using enum contract::metric::MemoryKind;
  prototypes.ForEach(
      [&](contract::prim::PrototypeId /*prim*/, const PrototypeRecord& record) {
        const PrototypeCopy& copy = record.copy;
        kinds.at(kPoints) += copy.points.bytes();
        kinds.at(kIndices) += base::quantity::BytesOf<PrototypeRecord>(1) +
                              copy.path.bytes() + copy.topology.bytes() +
                              copy.materials.bytes();
        kinds.at(kPrimvars) += copy.primvars.bytes();
        kinds.at(kInstances) += copy.placement.bytes();
      });
}

// Adds the bytes of `lights` to `kinds`. A light's instances count as
// instances, as the host copies count them. The rest of its copy and its
// record count as lights.
void AddLightBytes(
    const memory::IdTable<LightRecord, contract::prim::LightId>& lights,
    contract::metric::HeldByKind& kinds) {
  using enum contract::metric::MemoryKind;
  using base::quantity::BytesOf;
  lights.ForEach([&](contract::prim::LightId /*prim*/,
                     const LightRecord& record) {
    const std::span<const contract::prim::LightInstance> placed =
        record.copy.view.instances;
    Bytes instances = BytesOf<contract::prim::LightInstance>(placed.size());
    for (const contract::prim::LightInstance& instance : placed) {
      instances +=
          BytesOf<base::math::Transformd<base::math::Light, base::math::World>>(
              instance.to_world.size());
    }
    // The storage holds the instances. The min guards the subtraction.
    const Bytes copy = record.copy.storage.bytes();
    instances = std::min(instances, copy);
    kinds.at(kInstances) += instances;
    kinds.at(kLights) += BytesOf<LightRecord>(1) + (copy - instances);
  });
}

}  // namespace

Status Commit(Held& held, const contract::prim::ChangeSet& changes,
              RTCDevice device, std::string_view name,
              contract::metric::CommitFigures& figures) {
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
                      .and_then([&] { return RebuildTlas(held, device); });
      !done.has_value()) {
    return done;
  }
  ResolveColors(held, changes.ids);
  const Clock::time_point end = Clock::now();
  figures.tlas_time = end - built;
  figures.SetTotalTime(end - start);
  CountCommit(held, changes, figures);
  LogCommit(name, held, changes);
  return {};
}

contract::metric::HeldByKind CountHeld(const Held& held) {
  using enum contract::metric::MemoryKind;
  using base::quantity::BytesOf;
  const auto storage_bytes = [](const auto& copy) {
    return copy.storage.bytes();
  };
  contract::metric::HeldByKind kinds;
  AddPrototypeBytes(held.prototypes, kinds);
  AddLightBytes(held.lights, kinds);
  kinds.at(kLights) +=
      EmitterBytes(held.emitters) +
      BytesOf<base::colorimetry::Color>(held.light_colors.capacity());
  kinds.at(kCameras) = TableBytes(held.cameras, storage_bytes);
  kinds.at(kMaterials) =
      TableBytes(held.materials, storage_bytes) +
      BytesOf<base::colorimetry::Color>(held.base_colors.capacity());
  kinds.at(kTextures) = TableBytes(held.textures, storage_bytes);
  kinds.at(kInstances) += BytesOf<Placement>(held.placements.capacity());
  return kinds;
}

}  // namespace umbra::device::cpu::internal
