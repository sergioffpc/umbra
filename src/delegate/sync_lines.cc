// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines of loading the stage and of the sync are written here.
// src/delegate/sync_lines.h says what each line says.
//
// 1. Counts go through core::FormatCount, bytes through FormatBytes, and
//    times through FormatDuration. Those formats are fixed by
//    docs/adr/0023-phases-are-timed-and-reported.md. The load's IO goes
//    through core::FormatIoFigures, which uses the same formats.
// 2. The counts line names the types of prim in the order of
//    kPrimTypeNames. A type that may be left out at zero appears only when
//    any of it synced.
// 3. The work line orders the types of prim by their work, the most first.
//    It leaves out the types that did not sync.

#include "sync_lines.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/core/io_wait.h"
#include "umbra/core/number_format.h"
#include "umbra/core/plural.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {
namespace {

// A count with its noun, such as "1 light" or "3 lights".
std::string Counted(std::uint64_t count, std::string_view singular,
                    std::string_view plural) {
  return std::format("{} {}", core::FormatCount(count),
                     core::Plural(count, singular, plural));
}

// A type of prim as the work line names it, with its figures.
struct NamedSyncs {
  // The type's plural, as in "meshes 77.1 s".
  std::string_view name;
  // The type's syncs and their work.
  render::PrimSyncStatistics syncs;
};

}  // namespace

std::string LayersLine(const render::LoadStatistics& load) {
  return std::format("layers: {}, {} on disk ({} with no file)",
                     Counted(load.layers, "layer", "layers"),
                     core::FormatBytes(load.layer_bytes),
                     core::FormatCount(load.fileless_layers));
}

std::string LoadIoLine(const render::LoadStatistics& load) {
  return std::format("load: {}", core::FormatIoFigures(load.io));
}

std::string SyncCountsLine(const render::SyncStatistics& sync) {
  std::string line = "sync:";
  std::string_view separator = " ";
  for (std::size_t type = 0; type < render::kPrimTypes; ++type) {
    const render::PrimTypeName& name = render::kPrimTypeNames.at(type);
    const std::uint64_t prims = sync.prim_types.at(type).prims;
    if (prims == 0 && name.zero == render::ZeroSyncs::kOmitted) {
      continue;
    }
    line += separator;
    line += Counted(prims, name.singular, name.plural);
    if (static_cast<render::PrimType>(type) == render::PrimType::kMesh) {
      line += std::format(" ({} diced)", core::FormatCount(sync.dicing.meshes));
    }
    separator = ", ";
  }
  return line;
}

std::string SyncWorkLine(const render::SyncStatistics& sync) {
  std::array<NamedSyncs, render::kPrimTypes> named{};
  for (std::size_t type = 0; type < render::kPrimTypes; ++type) {
    named.at(type) = {
        .name = render::kPrimTypeNames.at(type).plural,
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

std::string DicingLine(const render::DicingStatistics& dicing) {
  return std::format(
      "dicing: {}, {} of work in {}, {} of CPU, {} → {} "
      "triangles",
      Counted(dicing.meshes, "mesh", "meshes"),
      core::FormatDuration(dicing.work), core::FormatDuration(dicing.wall),
      core::FormatDuration(dicing.cpu),
      core::FormatCount(dicing.cage_triangles),
      core::FormatCount(dicing.triangles));
}

std::string HostCopiesLine(const render::SyncStatistics& sync) {
  const render::HostCopyStatistics& bytes = sync.host_copies;
  return std::format(
      "host copies: {}: points {}, indices {}, primvars {}, instances {}, "
      "materials {}, lights {}, cameras {}",
      core::FormatBytes(sync.host_copy_bytes), core::FormatBytes(bytes.points),
      core::FormatBytes(bytes.indices), core::FormatBytes(bytes.primvars),
      core::FormatBytes(bytes.instances), core::FormatBytes(bytes.materials),
      core::FormatBytes(bytes.lights), core::FormatBytes(bytes.cameras));
}

}  // namespace umbra::delegate::internal
