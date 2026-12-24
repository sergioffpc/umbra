// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Builds the JSON objects of the report as a tree of
// umbra::base::bridge::json values. Each struct of the frame statistics has one
// function here, which lists the struct's figures. So a new figure of a struct
// has one place to go, next to the struct's other figures.
// include/umbra/contract/metric/report_json.h says what each object holds.
// apps/umbra/diagnostics.md documents the objects for the report's readers.

#include "umbra/contract/metric/report_json.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"

namespace umbra::contract::metric {
namespace {

using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;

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

// Returns the bytes a device holds, by kind, each under its name and
// "_bytes".
Value HeldKindsOf(const HeldByKind& held) {
  Object kinds;
  kinds.reserve(kMemoryKinds);
  for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
    kinds.push_back({
        .name = std::string(kMemoryKindNames.at(kind)) + "_bytes",
        .value = held.bytes.at(kind),
    });
  }
  return kinds;
}

// Returns `time` as a number of seconds, or null without it.
Value SecondsOrNull(const std::optional<PhaseTime>& time) {
  return time.has_value() ? SecondsOf(*time) : Value();
}

// Returns the members of the IO of a phase that reads or writes a file: its
// time blocked, its major faults, its block bytes, its network bytes, and
// the times sampled on FUSE mounts of the disk and of the network.
Object IoMembersOf(const base::machine::IoFigures& figures) {
  return Object{
      {.name = "blocked_seconds", .value = BlockedOf(figures)},
      {.name = "major_faults", .value = figures.major_faults},
      {.name = "read_bytes", .value = figures.read_bytes},
      {.name = "written_bytes", .value = figures.written_bytes},
      {
          .name = "network_read_bytes",
          .value = BytesOrNull(figures.network_read_bytes),
      },
      {
          .name = "network_written_bytes",
          .value = BytesOrNull(figures.network_written_bytes),
      },
      {
          .name = "sampled_disk_blocked_seconds",
          .value = SecondsOrNull(figures.sampled_disk_blocked),
      },
      {
          .name = "sampled_network_blocked_seconds",
          .value = SecondsOrNull(figures.sampled_network_blocked),
      },
  };
}

// Returns `members`, then the members of `figures` (IoMembersOf).
Object WithIo(Object members, const base::machine::IoFigures& figures) {
  for (base::bridge::json::Member& member : IoMembersOf(figures)) {
    members.push_back(std::move(member));
  }
  return members;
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

Value BytesOrNull(std::optional<base::quantity::Bytes> size) {
  return size.has_value() ? Value(*size) : Value();
}

Value BlockedOf(const base::machine::IoFigures& figures) {
  return figures.blocked.has_value() ? SecondsOf(*figures.blocked) : Value();
}

Value TimeCodeOf(std::optional<base::quantity::TimeCode> time_code) {
  if (!time_code.has_value()) {
    return {};
  }
  // Up to 2⁵³ in magnitude, a whole double is an exact integer. A larger
  // value stays a number.
  constexpr double kLargestExact = 9007199254740992.0;
  // The report holds a time code as its number.
  const double value = time_code->Value();
  if (std::trunc(value) == value && std::abs(value) <= kLargestExact) {
    return static_cast<std::int64_t>(value);
  }
  return value;
}

Value LoadOf(const LoadStatistics& load) {
  Object members{
      {.name = "seconds", .value = SecondsOf(load.time)},
      {.name = "layers", .value = load.layers},
      {.name = "prims", .value = load.prims},
      {.name = "layer_bytes", .value = load.layer_bytes},
      {.name = "fileless_layers", .value = load.fileless_layers},
  };
  return WithIo(std::move(members), load.io);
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
  const CommitFigures& figures = device.figures;
  return Object{
      {.name = "name", .value = device.name},
      {.name = "seconds", .value = SecondsOf(figures.time())},
      {.name = "held_bytes", .value = figures.held_bytes},
      {.name = "held_by_kind", .value = HeldKindsOf(figures.held_by_kind)},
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
  Object members{
      {.name = "seconds", .value = SecondsOf(write.time)},
      {.name = "bytes", .value = write.bytes},
      {.name = "vars", .value = write.vars},
      {.name = "channels", .value = write.channels},
      {.name = "compression", .value = write.compression},
  };
  return WithIo(std::move(members), write.io);
}

Value CheckpointOf(const CheckpointWriteStatistics& checkpoint) {
  Object members{
      {.name = "seconds", .value = SecondsOf(checkpoint.time)},
      {.name = "bytes", .value = checkpoint.bytes},
  };
  return WithIo(std::move(members), checkpoint.io);
}

Value HintOf(const Hint& hint) {
  Object figures;
  figures.reserve(hint.figures.size());
  for (const HintFigure& figure : hint.figures) {
    figures.push_back(
        {.name = figure.name, .value = HintFigureOf(figure.value)});
  }
  Object members{{.name = "rule", .value = hint.rule}};
  if (!hint.render_node.IsEmpty()) {
    members.push_back(
        {.name = "render_node", .value = std::string(hint.render_node.Text())});
  }
  if (!hint.device.empty()) {
    members.push_back({.name = "device", .value = hint.device});
  }
  members.push_back({.name = "figures", .value = std::move(figures)});
  members.push_back({.name = "finding", .value = hint.finding});
  members.push_back({.name = "remedy", .value = hint.remedy});
  return members;
}

}  // namespace umbra::contract::metric
