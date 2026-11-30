// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the debug lines of loading the stage and of the sync are written.
// What each line says: see src/delegate/sync_lines.h.
//
// 1. Counts go through core::FormatCount, bytes through FormatBytes and
//    times through FormatDuration, the formats ADR 0023 fixes; the load's
//    IO through core::FormatIoFigures, which uses the same.
// 2. The counts line names the types of prim in the order of
//    kPrimTypeNames, those that may be left out at zero only when any
//    synced.
// 3. The work line orders the types of prim by their work, the most first,
//    and leaves out those that did not sync.

#include "sync_lines.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "plural.h"
#include "umbra/core/io_wait.h"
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

std::string LoadIoLine(const LoadStatistics& load) {
  return std::format("load: {}", core::FormatIoFigures(load.io));
}

std::string SyncCountsLine(const SyncStatistics& sync) {
  std::string line = "sync:";
  std::string_view separator = " ";
  for (std::size_t type = 0; type < kPrimTypes; ++type) {
    const PrimTypeName& name = kPrimTypeNames.at(type);
    const std::uint64_t prims = sync.prim_types.at(type).prims;
    if (prims == 0 && name.zero == ZeroSyncs::kOmitted) {
      continue;
    }
    line += separator;
    line += Counted(prims, name.singular, name.plural);
    if (static_cast<PrimType>(type) == PrimType::kMesh) {
      line += std::format(" ({} diced)", core::FormatCount(sync.dicing.meshes));
    }
    separator = ", ";
  }
  return line;
}

std::string SyncWorkLine(const SyncStatistics& sync) {
  std::array<NamedSyncs, kPrimTypes> named{};
  for (std::size_t type = 0; type < kPrimTypes; ++type) {
    named.at(type) = {
        .name = kPrimTypeNames.at(type).plural,
        .syncs = sync.prim_types.at(type),
    };
  }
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
