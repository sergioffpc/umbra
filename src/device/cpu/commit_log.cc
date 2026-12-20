// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The trace log of a CPU device's commits. See src/device/cpu/commit_log.h
// for what it says.
//
// How:
//
// 1. Before the ids apply, each prototype removed that the device holds is
//    logged as dropped, by path.
// 2. After the commit, unless trace logging is off, it logs each prototype
//    added or updated. The line gives what happened to its BVH, its
//    triangles and its time steps. It logs each shaped light with the
//    shape's name.
// 3. It logs the TLAS with its counts of prototype and light instances,
//    from its placements.

#include "commit_log.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "bvh.h"
#include "copies.h"
#include "held.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/accel_update.h"
#include "umbra/device/memory/id_table.h"

namespace umbra::device::cpu::internal {
namespace {

// Returns in words what the last commit did to `record`'s BVH, and why:
// "built", "refitted, 3 of 8".
std::string DescribeEvent(const PrototypeRecord& record) {
  if (!record.event.has_value()) {
    return "built";
  }
  switch (*record.event) {
    case memory::AccelUpdate::kKeep:
      return "kept";
    case memory::AccelUpdate::kRebuildTopology:
      return "rebuilt, its topology changed";
    case memory::AccelUpdate::kRebuildToRefit:
      return "rebuilt to be refitted, its points changed";
    case memory::AccelUpdate::kRebuildPoints:
      return "rebuilt, its motion samples or points changed";
    case memory::AccelUpdate::kRebuildAfterRefits:
      return std::format("rebuilt after {} refits", memory::kMaxRefits);
    case memory::AccelUpdate::kRefit:
      return std::format("refitted, {} of {}", record.refits,
                         memory::kMaxRefits);
  }
  return {};
}

// Logs prototype `prim` of `held`, by path. The line gives its BVH's event,
// its triangles and its time steps (motion samples). It logs nothing when
// the prototype is not held.
void LogPrototype(std::string_view name, const Held& held,
                  contract::prim::PrototypeId prim) {
  const PrototypeRecord* const record = held.prototypes.Find(prim);
  if (record == nullptr) {
    return;
  }
  const std::size_t samples = record->copy.view.points.size();
  const std::size_t triangles = record->copy.view.triangles.size();
  UMBRA_LOG_TRACE(kDevice,
                  "{}: prototype {}: BVH {} ({} triangle{}, {} time step{})",
                  name, record->copy.view.path, DescribeEvent(*record),
                  base::diagnostic::FormatCount(triangles),
                  triangles == 1 ? "" : "s", samples, samples == 1 ? "" : "s");
}

// Logs light `prim` of `held`, by path, with its shape's name. It logs only
// a light that has a shape, and so a BVH.
void LogLight(std::string_view name, const Held& held,
              contract::prim::LightId prim) {
  const LightRecord* const record = held.lights.Find(prim);
  if (record != nullptr && record->shape.has_value()) {
    UMBRA_LOG_TRACE(
        kDevice, "{}: light {}: BVH built ({})", name, record->copy.view.path,
        contract::prim::kLightShapeNames.at(record->copy.view.shape.index()));
  }
}

// Logs the TLAS of `held`: its prototype and light instances.
void LogTlas(std::string_view name, const Held& held) {
  const auto lights = static_cast<std::size_t>(
      std::ranges::count_if(held.placements, [](const Placement& placement) {
        return std::holds_alternative<contract::prim::LightId>(placement.prim);
      }));
  const std::size_t prototypes = held.placements.size() - lights;
  UMBRA_LOG_TRACE(kDevice,
                  "{}: TLAS rebuilt: {} prototype instances, {} light "
                  "instances",
                  name, base::diagnostic::FormatCount(prototypes),
                  base::diagnostic::FormatCount(lights));
}

}  // namespace

void LogDropped(std::string_view name, const Held& held,
                std::span<const contract::prim::PrototypeId> removed) {
  for (const contract::prim::PrototypeId prim : removed) {
    if (const PrototypeRecord* const record = held.prototypes.Find(prim);
        record != nullptr) {
      UMBRA_LOG_TRACE(kDevice, "{}: prototype {}: BVH dropped", name,
                      record->copy.view.path);
    }
  }
}

void LogCommit(std::string_view name, const Held& held,
               const contract::prim::ChangeSet& changes) {
  if (!base::diagnostic::IsLogEnabled(base::diagnostic::LogComponent::kDevice,
                                      base::diagnostic::LogLevel::kTrace)) {
    return;
  }
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    LogPrototype(name, held, prototype.id);
  }
  for (const contract::prim::UpdatedPrototype& updated :
       changes.prototypes.updated) {
    LogPrototype(name, held, updated.prototype.id);
  }
  for (const std::span<const contract::prim::Light> lights :
       {changes.lights.added, changes.lights.updated}) {
    for (const contract::prim::Light& light : lights) {
      LogLight(name, held, light.id);
    }
  }
  LogTlas(name, held);
}

}  // namespace umbra::device::cpu::internal
