// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the debug lines of loading the stage and of the sync are written.
// What each line says: see src/delegate/sync_lines.h.
//
// 1. Counts go through core::FormatCount, bytes through FormatBytes and
//    times through FormatDuration, the formats ADR 0023 fixes.
// 2. The work line orders the types of prim by their work, the most first,
//    and leaves out those that did not sync.

#include "sync_lines.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "plural.h"
#include "umbra/core/number_format.h"
#include "umbra/delegate/frame_statistics.h"

namespace umbra::delegate::internal {
namespace {

// "1 light", "3 lights".
std::string Counted(std::uint64_t count, std::string_view singular,
                    std::string_view plural) {
  return std::format("{} {}", core::FormatCount(count),
                     Plural(count, singular, plural));
}

// A type of prim as the work line names it, with its figures.
struct NamedSyncs {
  // Its plural, as in "meshes 77.1 s".
  std::string_view name;
  // Its syncs and their work.
  PrimSyncStatistics syncs;
};

}  // namespace

std::string LayersLine(const LoadStatistics& load) {
  return std::format("layers: {}, {} on disk ({} with no file)",
                     Counted(load.layers, "layer", "layers"),
                     core::FormatBytes(load.layer_bytes),
                     core::FormatCount(load.fileless_layers));
}

std::string SyncCountsLine(const SyncStatistics& sync) {
  std::string line =
      std::format("sync: {} ({} diced), {}, {}, {}",
                  Counted(sync.meshes.prims, "mesh", "meshes"),
                  core::FormatCount(sync.dicing.meshes),
                  Counted(sync.lights.prims, "light", "lights"),
                  Counted(sync.cameras.prims, "camera", "cameras"),
                  Counted(sync.materials.prims, "material", "materials"));
  if (sync.instancers.prims > 0) {
    line += ", " + Counted(sync.instancers.prims, "instancer", "instancers");
  }
  if (sync.settings.prims > 0) {
    line += ", " +
            Counted(sync.settings.prims, "render settings", "render settings");
  }
  if (sync.unsupported.prims > 0) {
    line += ", " + Counted(sync.unsupported.prims, "unsupported rprim",
                           "unsupported rprims");
  }
  return line;
}

std::string SyncWorkLine(const SyncStatistics& sync) {
  std::array named = {
      NamedSyncs{.name = "meshes", .syncs = sync.meshes},
      NamedSyncs{.name = "materials", .syncs = sync.materials},
      NamedSyncs{.name = "lights", .syncs = sync.lights},
      NamedSyncs{.name = "cameras", .syncs = sync.cameras},
      NamedSyncs{.name = "instancers", .syncs = sync.instancers},
      NamedSyncs{.name = "render settings", .syncs = sync.settings},
      NamedSyncs{.name = "unsupported rprims", .syncs = sync.unsupported},
  };
  std::ranges::stable_sort(named,
                           [](const NamedSyncs& lhs, const NamedSyncs& rhs) {
                             return lhs.syncs.work > rhs.syncs.work;
                           });
  std::string line = "sync work:";
  std::string_view separator = " ";
  for (const NamedSyncs& type : named) {
    if (type.syncs.prims == 0) {
      continue;
    }
    line += std::format("{}{} {}", separator, type.name,
                        core::FormatDuration(type.syncs.work));
    separator = ", ";
  }
  if (separator == " ") {
    line += " none";
  }
  return line;
}

std::string DicingLine(const DicingStatistics& dicing) {
  return std::format(
      "dicing: {}, {} of work in {}, {} of CPU, {} → {} "
      "triangles",
      Counted(dicing.meshes, "mesh", "meshes"),
      core::FormatDuration(dicing.work), core::FormatDuration(dicing.wall),
      core::FormatDuration(dicing.cpu),
      core::FormatCount(dicing.cage_triangles),
      core::FormatCount(dicing.triangles));
}

std::string HostCopiesLine(const SyncStatistics& sync) {
  const HostCopyStatistics& bytes = sync.host_copies;
  return std::format(
      "host copies: {}: points {}, indices {}, primvars {}, instances {}, "
      "materials {}, lights {}, cameras {}",
      core::FormatBytes(sync.host_copy_bytes), core::FormatBytes(bytes.points),
      core::FormatBytes(bytes.indices), core::FormatBytes(bytes.primvars),
      core::FormatBytes(bytes.instances), core::FormatBytes(bytes.materials),
      core::FormatBytes(bytes.lights), core::FormatBytes(bytes.cameras));
}

}  // namespace umbra::delegate::internal
