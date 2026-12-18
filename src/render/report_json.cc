// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The objects of the report, built as a tree of umbra::ext::json values.
// Each struct of the frame statistics has one function here. So a figure
// added to a struct is added to the report next to its siblings.
// include/umbra/render/report_json.h says what each object holds.
// apps/umbra/diagnostics.md documents the objects for the report's readers.

#include "umbra/render/report_json.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "umbra/core/io_wait.h"
#include "umbra/device/commit_figures.h"
#include "umbra/ext/json/json.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/hints.h"

namespace umbra::render {
namespace {

using ::umbra::ext::json::Object;
using ::umbra::ext::json::Value;

// Returns the syncs of one type of prim: their count and their summed work.
Value PrimSyncsOf(const PrimSyncStatistics& syncs) {
  return Object{
      {.name = "prims", .value = syncs.prims},
      {.name = "work_seconds", .value = SecondsOf(syncs.work)},
  };
}

// Returns the syncs of each type of prim of `sync`, each under its key in
// kPrimTypeNames.
Value PrimTypesOf(const SyncStatistics& sync) {
  Object types;
  types.reserve(kPrimTypes);
  for (std::size_t type = 0; type < kPrimTypes; ++type) {
    types.push_back({
        .name = std::string(kPrimTypeNames.at(type).key),
        .value = PrimSyncsOf(sync.prim_types.at(type)),
    });
  }
  return types;
}

// Returns the dicings: the meshes, their work, wall and CPU time, and
// their triangles before and after dicing.
Value DicingOf(const DicingStatistics& dicing) {
  return Object{
      {.name = "meshes", .value = dicing.meshes},
      {.name = "work_seconds", .value = SecondsOf(dicing.work)},
      {.name = "seconds", .value = SecondsOf(dicing.wall)},
      {.name = "cpu_seconds", .value = SecondsOf(dicing.cpu)},
      {.name = "cage_triangles", .value = dicing.cage_triangles},
      {.name = "triangles", .value = dicing.triangles},
  };
}

// Returns the bytes of the host copies, by kind.
Value HostCopiesOf(const HostCopyStatistics& bytes) {
  return Object{
      {.name = "points_bytes", .value = bytes.points},
      {.name = "indices_bytes", .value = bytes.indices},
      {.name = "primvars_bytes", .value = bytes.primvars},
      {.name = "instances_bytes", .value = bytes.instances},
      {.name = "materials_bytes", .value = bytes.materials},
      {.name = "lights_bytes", .value = bytes.lights},
      {.name = "cameras_bytes", .value = bytes.cameras},
  };
}

// Returns a figure that a hint read. A whole value becomes an integer, as
// bytes and counts are. Any other value stays a number, as most seconds
// and shares are.
Value HintFigureOf(double value) {
  // Up to 2⁵³, a double holds every integer exactly.
  constexpr double kLargestExact = 9007199254740992.0;
  if (value >= 0.0 && std::trunc(value) == value && value <= kLargestExact) {
    return static_cast<std::uint64_t>(value);
  }
  return value;
}

}  // namespace

Value TextOrNull(const std::string& text) {
  return text.empty() ? Value() : Value(text);
}

Value SecondsOf(PhaseTime time) { return time.count(); }

Value CountOrNull(std::optional<std::uint64_t> count) {
  return count.has_value() ? Value(*count) : Value();
}

Value BlockedOf(const core::IoFigures& figures) {
  return figures.blocked.has_value() ? SecondsOf(*figures.blocked) : Value();
}

Value TimeCodeOf(std::optional<double> time_code) {
  if (!time_code.has_value()) {
    return {};
  }
  // Up to 2⁵³ in magnitude, a whole double is an exact integer. A larger
  // value stays a number.
  constexpr double kLargestExact = 9007199254740992.0;
  if (std::trunc(*time_code) == *time_code &&
      std::abs(*time_code) <= kLargestExact) {
    return static_cast<std::int64_t>(*time_code);
  }
  return *time_code;
}

Value LoadOf(const LoadStatistics& load) {
  return Object{
      {.name = "seconds", .value = SecondsOf(load.time)},
      {.name = "layers", .value = load.layers},
      {.name = "prims", .value = load.prims},
      {.name = "layer_bytes", .value = load.layer_bytes},
      {.name = "fileless_layers", .value = load.fileless_layers},
      {.name = "blocked_seconds", .value = BlockedOf(load.io)},
      {.name = "major_faults", .value = load.io.major_faults},
      {.name = "read_bytes", .value = load.io.read_bytes},
      {.name = "written_bytes", .value = load.io.written_bytes},
      {
          .name = "network_read_bytes",
          .value = CountOrNull(load.io.network_read_bytes),
      },
      {
          .name = "network_written_bytes",
          .value = CountOrNull(load.io.network_written_bytes),
      },
  };
}

Value SyncOf(const SyncStatistics& sync) {
  return Object{
      {.name = "seconds", .value = SecondsOf(sync.time)},
      {.name = "prims", .value = sync.prims},
      {.name = "triangles", .value = sync.triangles},
      {.name = "host_copy_bytes", .value = sync.host_copy_bytes},
      {.name = "host_copies", .value = HostCopiesOf(sync.host_copies)},
      {.name = "prim_types", .value = PrimTypesOf(sync)},
      {.name = "dicing", .value = DicingOf(sync.dicing)},
  };
}

Value DeviceCommitOf(const DeviceCommitStatistics& device) {
  const device::CommitFigures& figures = device.figures;
  return Object{
      {.name = "name", .value = device.name},
      {.name = "seconds", .value = SecondsOf(figures.time())},
      {.name = "held_bytes", .value = figures.held_bytes},
      {.name = "copied_bytes", .value = figures.copied_bytes},
      {.name = "copy_seconds", .value = SecondsOf(figures.copy_time)},
      {.name = "structures_kept", .value = figures.structures_kept},
      {.name = "structures_refit", .value = figures.structures_refit},
      {.name = "structures_rebuilt", .value = figures.structures_rebuilt},
      {
          .name = "structures_seconds",
          .value = SecondsOf(figures.structures_time),
      },
      {.name = "tlas_instances", .value = figures.tlas_instances},
      {.name = "tlas_seconds", .value = SecondsOf(figures.tlas_time)},
  };
}

Value DenoiseOf(const DenoiseStatistics& denoise) {
  return Object{
      {.name = "seconds", .value = SecondsOf(denoise.time)},
      {.name = "device", .value = denoise.device},
  };
}

Value WriteOf(const WriteStatistics& write) {
  return Object{
      {.name = "seconds", .value = SecondsOf(write.time)},
      {.name = "bytes", .value = write.bytes},
      {.name = "vars", .value = write.vars},
      {.name = "channels", .value = write.channels},
      {.name = "compression", .value = write.compression},
      {.name = "blocked_seconds", .value = BlockedOf(write.io)},
      {.name = "major_faults", .value = write.io.major_faults},
      {.name = "read_bytes", .value = write.io.read_bytes},
      {.name = "written_bytes", .value = write.io.written_bytes},
      {
          .name = "network_read_bytes",
          .value = CountOrNull(write.io.network_read_bytes),
      },
      {
          .name = "network_written_bytes",
          .value = CountOrNull(write.io.network_written_bytes),
      },
  };
}

Value HintOf(const Hint& hint) {
  Object figures;
  figures.reserve(hint.figures.size());
  for (const HintFigure& figure : hint.figures) {
    figures.push_back(
        {.name = figure.name, .value = HintFigureOf(figure.value)});
  }
  Object members{{.name = "rule", .value = hint.rule}};
  if (!hint.render_node.empty()) {
    members.push_back({.name = "render_node", .value = hint.render_node});
  }
  members.push_back({.name = "figures", .value = std::move(figures)});
  members.push_back({.name = "finding", .value = hint.finding});
  members.push_back({.name = "remedy", .value = hint.remedy});
  return members;
}

}  // namespace umbra::render
