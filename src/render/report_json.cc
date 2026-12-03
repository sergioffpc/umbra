// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The objects of the report, built as a tree of umbra::ext::json values: one
// function per struct of the frame statistics, so that a figure added to a
// struct is added to the report next to its siblings. What each object
// holds is in include/umbra/render/report_json.h; the README documents
// them for the report's readers.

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

// The syncs of one type of prim: their count and their summed work.
Value PrimSyncsOf(const PrimSyncStatistics& syncs) {
  return Object{
      {.name = "prims", .value = syncs.prims},
      {.name = "work_seconds", .value = SecondsOf(syncs.work)},
  };
}

// The syncs of each type of prim of `sync`, under its key in
// delegate::kPrimTypeNames.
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

// The dicings: the meshes, their work, wall and CPU time, and their
// triangles before and after.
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

// The bytes of the host copies, by kind.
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

// A figure a hint read: an integer when it is one, as its bytes and counts
// are, else a number, as its seconds and shares are.
Value HintFigureOf(double value) {
  // Below 2^53 a double holds every integer exactly.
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

Value BlockedOf(const core::IoFigures& figures) {
  return figures.blocked.has_value() ? SecondsOf(*figures.blocked) : Value();
}

Value TimeCodeOf(std::optional<double> frame) {
  if (!frame.has_value()) {
    return {};
  }
  // Beyond 2^53 a double holds only integers, and those convert exactly.
  constexpr double kLargestExact = 9007199254740992.0;
  if (std::trunc(*frame) == *frame && std::abs(*frame) <= kLargestExact) {
    return static_cast<std::int64_t>(*frame);
  }
  return *frame;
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
      {.name = "top_level_instances", .value = figures.top_level_instances},
      {.name = "top_level_seconds", .value = SecondsOf(figures.top_level_time)},
  };
}

Value DeviceRenderOf(const DeviceRenderStatistics& device) {
  return Object{
      {.name = "name", .value = device.name},
      {.name = "passes", .value = device.passes},
      {.name = "seconds", .value = SecondsOf(device.time)},
      {.name = "waiting_seconds", .value = SecondsOf(device.waiting)},
  };
}

Value MergeOf(const MergeStatistics& merge) {
  return Object{
      {.name = "seconds", .value = SecondsOf(merge.time)},
      {.name = "films", .value = merge.films},
      {.name = "bytes", .value = merge.bytes},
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
  };
}

Value CheckpointsOf(const CheckpointStatistics& checkpoints) {
  return Object{
      {.name = "seconds", .value = SecondsOf(checkpoints.time)},
      {.name = "written", .value = checkpoints.written},
      {.name = "bytes", .value = checkpoints.bytes},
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
