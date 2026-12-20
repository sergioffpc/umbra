// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines of loading the stage and of the sync are written here.
// src/render/frontend/session/sync_lines.h says what each line says.
//
// 1. Counts go through base::diagnostic::FormatCount, and times through
//    FormatDuration. Those formats are fixed by
//    docs/adr/0023-phases-are-timed-and-reported.md. A size in bytes writes
//    itself (include/umbra/base/quantity/quantity_format.h). The load's IO goes
//    through base::machine::FormatIoFigures, which uses the same formats.
// 2. The counts line names the types of prim in the order of
//    kPrimTypeNames. A type that may be left out at zero appears only when
//    any of it synced.
// 3. The work line orders the types of prim by their work, the most first.
//    It leaves out the types that did not sync.

#include "sync_lines.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::render::frontend::session {
namespace {

// A count with its noun, such as "1 light" or "3 lights".
template <base::quantity::Numbered Tag>
std::string Counted(base::quantity::Count<Tag> count, std::string_view singular,
                    std::string_view plural) {
  return std::format("{} {}", base::diagnostic::FormatCount(count),
                     base::diagnostic::Plural(count, singular, plural));
}

// A type of prim as the work line names it, with its figures.
struct NamedSyncs {
  // The type's plural, as in "meshes 77.1 s".
  std::string_view name;
  // The type's syncs and their work.
  contract::metric::PrimSyncStatistics syncs;
};

}  // namespace

std::string LayersLine(const contract::metric::LoadStatistics& load) {
  return std::format("layers: {}, {} on disk ({} with no file)",
                     Counted(load.layers, "layer", "layers"), load.layer_bytes,
                     base::diagnostic::FormatCount(load.fileless_layers));
}

std::string LoadIoLine(const contract::metric::LoadStatistics& load) {
  return std::format("load: {}", base::machine::FormatIoFigures(load.io));
}

std::string SyncCountsLine(const contract::metric::SyncStatistics& sync) {
  std::string line = "sync:";
  std::string_view separator = " ";
  for (std::size_t type = 0; type < contract::metric::kPrimTypes; ++type) {
    const contract::metric::PrimTypeName& name =
        contract::metric::kPrimTypeNames.at(type);
    const contract::metric::PrimCount prims = sync.prim_types.at(type).prims;
    if (prims == contract::metric::PrimCount() &&
        name.zero == contract::metric::ZeroSyncs::kOmitted) {
      continue;
    }
    line += separator;
    line += Counted(prims, name.singular, name.plural);
    if (static_cast<contract::metric::PrimType>(type) ==
        contract::metric::PrimType::kMesh) {
      line += std::format(" ({} diced)",
                          base::diagnostic::FormatCount(sync.dicing.meshes));
    }
    separator = ", ";
  }
  return line;
}

std::string SyncWorkLine(const contract::metric::SyncStatistics& sync) {
  std::array<NamedSyncs, contract::metric::kPrimTypes> named{};
  for (std::size_t type = 0; type < contract::metric::kPrimTypes; ++type) {
    named.at(type) = {
        .name = contract::metric::kPrimTypeNames.at(type).plural,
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
    if (type.syncs.prims == contract::metric::PrimCount()) {
      continue;
    }
    line += std::format("{}{} {}", separator, type.name,
                        base::diagnostic::FormatDuration(type.syncs.work));
    separator = ", ";
  }
  if (separator == " ") {
    line += " none";
  }
  return line;
}

std::string DicingLine(const contract::metric::DicingStatistics& dicing) {
  return std::format(
      "dicing: {}, {} of work in {}, {} of CPU, {} → {} "
      "triangles",
      Counted(dicing.meshes, "mesh", "meshes"),
      base::diagnostic::FormatDuration(dicing.work),
      base::diagnostic::FormatDuration(dicing.wall),
      base::diagnostic::FormatDuration(dicing.cpu),
      base::diagnostic::FormatCount(dicing.cage_triangles),
      base::diagnostic::FormatCount(dicing.triangles));
}

std::string HostCopiesLine(const contract::metric::SyncStatistics& sync) {
  const contract::metric::HostCopyStatistics& bytes = sync.host_copies;
  return std::format(
      "host copies: {}: points {}, indices {}, primvars {}, instances {}, "
      "materials {}, lights {}, cameras {}",
      sync.host_copy_bytes, bytes.points, bytes.indices, bytes.primvars,
      bytes.instances, bytes.materials, bytes.lights, bytes.cameras);
}

}  // namespace umbra::render::frontend::session
