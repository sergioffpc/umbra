// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How RenderNodeFigures is written and read
// (src/network/protocol/figures_wire.h). The figures go struct by struct, and
// member by member, in the order in which the structs declare them
// (include/umbra/network/protocol/render_node_figures.h,
// include/umbra/contract/metric/frame_statistics.h). Each function that writes
// a struct has one beside it that reads the same members in the same order. A
// member added to one is added to the other.
//
// src/network/protocol/wire.h says how each kind of member becomes bytes.

#include "figures_wire.h"

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "wire.h"

namespace umbra::network::protocol::internal {
namespace {

// The fewest bytes of a device's figures: its name's length, its fit, its
// commit's nine numbers and its held bytes by kind, its products' count and
// its waiting.
constexpr std::uint64_t kDeviceFiguresBytes =
    std::uint64_t{8} + 1 +
    ((std::uint64_t{9} + contract::metric::kMemoryKinds) * 8) + 8 + 8;
// The bytes of a device's render of a product: its passes, its batches,
// three times, its samples dropped and its rays of three kinds.
constexpr std::uint64_t kProductFiguresBytes = std::uint64_t{9} * 8;

// What a phase read, wrote and waited for.
void PutIo(WireWriter& out, const base::machine::IoFigures& figures) {
  PutOptionalDuration(out, figures.blocked);
  out.Put(figures.major_faults);
  PutBytes(out, figures.read_bytes);
  PutBytes(out, figures.written_bytes);
  PutOptionalBytes(out, figures.network_read_bytes);
  PutOptionalBytes(out, figures.network_written_bytes);
  PutOptionalDuration(out, figures.sampled_disk_blocked);
  PutOptionalDuration(out, figures.sampled_network_blocked);
}

// The figures PutIo wrote.
base::machine::IoFigures GetIo(WireReader& wire) {
  base::machine::IoFigures figures;
  figures.blocked = GetOptionalSeconds(wire);
  figures.major_faults = wire.Get<base::machine::MajorFaultCount>();
  figures.read_bytes = GetBytes(wire);
  figures.written_bytes = GetBytes(wire);
  figures.network_read_bytes = GetOptionalBytes(wire);
  figures.network_written_bytes = GetOptionalBytes(wire);
  figures.sampled_disk_blocked = GetOptionalSeconds(wire);
  figures.sampled_network_blocked = GetOptionalSeconds(wire);
  return figures;
}

// The load of the stage.
void PutLoad(WireWriter& out, const contract::metric::LoadStatistics& load) {
  PutDuration(out, load.time);
  out.Put(load.layers);
  out.Put(load.prims);
  PutBytes(out, load.layer_bytes);
  out.Put(load.fileless_layers);
  PutIo(out, load.io);
}

// The load PutLoad wrote.
contract::metric::LoadStatistics GetLoad(WireReader& wire) {
  contract::metric::LoadStatistics load;
  load.time = GetSeconds(wire);
  load.layers = wire.Get<contract::metric::LayerCount>();
  load.prims = wire.Get<contract::metric::PrimCount>();
  load.layer_bytes = GetBytes(wire);
  load.fileless_layers = wire.Get<contract::metric::LayerCount>();
  load.io = GetIo(wire);
  return load;
}

// The sync of a frame. Its prim types go in the order of PrimType, and their
// number is fixed, so no count goes before them.
void PutSync(WireWriter& out, const contract::metric::SyncStatistics& sync) {
  PutDuration(out, sync.time);
  out.Put(sync.prims);
  out.Put(sync.triangles);
  PutBytes(out, sync.host_copy_bytes);
  const contract::metric::HostCopyStatistics& copies = sync.host_copies;
  for (const base::quantity::Bytes bytes : {
           copies.points,
           copies.indices,
           copies.primvars,
           copies.instances,
           copies.materials,
           copies.lights,
           copies.cameras,
       }) {
    PutBytes(out, bytes);
  }
  for (const contract::metric::PrimSyncStatistics& type : sync.prim_types) {
    out.Put(type.prims);
    PutDuration(out, type.work);
  }
  const contract::metric::DicingStatistics& dicing = sync.dicing;
  out.Put(dicing.meshes);
  PutDuration(out, dicing.work);
  PutDuration(out, dicing.wall);
  PutDuration(out, dicing.cpu);
  out.Put(dicing.cage_triangles);
  out.Put(dicing.triangles);
}

// The sync PutSync wrote.
contract::metric::SyncStatistics GetSync(WireReader& wire) {
  contract::metric::SyncStatistics sync;
  sync.time = GetSeconds(wire);
  sync.prims = wire.Get<contract::metric::PrimCount>();
  sync.triangles = wire.Get<contract::metric::TriangleCount>();
  sync.host_copy_bytes = GetBytes(wire);
  contract::metric::HostCopyStatistics& copies = sync.host_copies;
  for (base::quantity::Bytes* const bytes : {
           &copies.points,
           &copies.indices,
           &copies.primvars,
           &copies.instances,
           &copies.materials,
           &copies.lights,
           &copies.cameras,
       }) {
    *bytes = GetBytes(wire);
  }
  for (contract::metric::PrimSyncStatistics& type : sync.prim_types) {
    type.prims = wire.Get<contract::metric::PrimCount>();
    type.work = GetSeconds(wire);
  }
  contract::metric::DicingStatistics& dicing = sync.dicing;
  dicing.meshes = wire.Get<contract::metric::DicedMeshCount>();
  dicing.work = GetSeconds(wire);
  dicing.wall = GetSeconds(wire);
  dicing.cpu = GetSeconds(wire);
  dicing.cage_triangles = wire.Get<contract::metric::TriangleCount>();
  dicing.triangles = wire.Get<contract::metric::TriangleCount>();
  return sync;
}

// One device's commit of a frame, the bytes held by kind as PutKinds writes
// them.
void PutCommit(WireWriter& out, const contract::metric::CommitFigures& commit) {
  PutBytes(out, commit.held_bytes);
  PutKinds(out, commit.held_by_kind);
  PutBytes(out, commit.copied_bytes);
  PutDuration(out, commit.copy_time);
  out.Put(commit.structures_kept);
  out.Put(commit.structures_refit);
  out.Put(commit.structures_rebuilt);
  PutDuration(out, commit.structures_time);
  out.Put(commit.tlas_instances);
  PutDuration(out, commit.tlas_time);
}

// The commit PutCommit wrote.
contract::metric::CommitFigures GetCommit(WireReader& wire) {
  contract::metric::CommitFigures commit;
  commit.held_bytes = GetBytes(wire);
  commit.held_by_kind = GetKinds(wire);
  commit.copied_bytes = GetBytes(wire);
  commit.copy_time = GetSeconds(wire);
  commit.structures_kept = wire.Get<contract::metric::StructureCount>();
  commit.structures_refit = wire.Get<contract::metric::StructureCount>();
  commit.structures_rebuilt = wire.Get<contract::metric::StructureCount>();
  commit.structures_time = GetSeconds(wire);
  commit.tlas_instances = wire.Get<contract::metric::TlasInstanceCount>();
  commit.tlas_time = GetSeconds(wire);
  return commit;
}

// The periods of a CPU quota, when there are any: those that passed, then those
// throttled.
void PutQuotaPeriods(
    WireWriter& out,
    const std::optional<base::machine::QuotaPeriods>& periods) {
  out.Put<std::uint8_t>(periods.has_value() ? 1 : 0);
  if (periods.has_value()) {
    out.Put(periods->passed);
    out.Put(periods->throttled);
  }
}

// The periods PutQuotaPeriods wrote. A byte above 1 fails the reader.
std::optional<base::machine::QuotaPeriods> GetQuotaPeriods(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
  }
  if (has != 1) {
    return std::nullopt;
  }
  base::machine::QuotaPeriods periods;
  periods.passed = wire.Get<base::machine::QuotaPeriodCount>();
  periods.throttled = wire.Get<base::machine::QuotaPeriodCount>();
  return periods;
}

// The state of the machine over the frame.
void PutSystem(WireWriter& out, const base::machine::SystemFigures& system) {
  out.Put(system.major_faults);
  PutOptionalDuration(out, system.memory_stalled);
  PutOptionalBytes(out, system.memory_limit);
  out.Put(system.memory_limit_reached);
  PutOptional(out, system.cpu_limit);
  PutDuration(out, system.throttled);
  PutQuotaPeriods(out, system.quota_periods);
  out.Put(system.cpus);
  PutOptionalDuration(out, system.cpu_pressure);
  PutOptionalDuration(out, system.cpu_usage);
}

// The state PutSystem wrote.
base::machine::SystemFigures GetSystem(WireReader& wire) {
  base::machine::SystemFigures system;
  system.major_faults = wire.Get<base::machine::MajorFaultCount>();
  system.memory_stalled = GetOptionalSeconds(wire);
  system.memory_limit = GetOptionalBytes(wire);
  system.memory_limit_reached = wire.Get<base::machine::MemoryLimitHitCount>();
  system.cpu_limit = GetOptional<double>(wire);
  system.throttled = GetSeconds(wire);
  system.quota_periods = GetQuotaPeriods(wire);
  system.cpus = wire.Get<base::machine::CpuCount>();
  system.cpu_pressure = GetOptionalSeconds(wire);
  system.cpu_usage = GetOptionalSeconds(wire);
  return system;
}

// One device over the frame: its commit, then its render of each product.
void PutDevice(WireWriter& out, const DeviceFigures& device) {
  out.PutString(device.name);
  out.Put(device.fit);
  PutCommit(out, device.commit);
  out.Put<std::uint64_t>(device.products.size());
  for (const DeviceProductFigures& product : device.products) {
    out.PutPasses(product.passes);
    out.PutBatches(product.batches);
    PutDuration(out, product.batch_time);
    PutDuration(out, product.time);
    PutDuration(out, product.waiting);
    out.Put(product.dropped_samples);
    out.Put(product.rays.camera);
    out.Put(product.rays.bounce);
    out.Put(product.rays.shadow);
  }
  PutDuration(out, device.waiting);
}

// The device PutDevice wrote.
DeviceFigures GetDevice(WireReader& wire) {
  DeviceFigures device;
  device.name = wire.GetString();
  device.fit = wire.GetEnum(contract::metric::CommitFit::kSatOut);
  device.commit = GetCommit(wire);
  const std::uint64_t products = wire.GetCount(kProductFiguresBytes);
  for (std::uint64_t product = 0; product < products && !wire.HasFailed();
       ++product) {
    DeviceProductFigures& rendered = device.products.emplace_back();
    rendered.passes = wire.GetPasses();
    rendered.batches = wire.GetBatches();
    rendered.batch_time = GetSeconds(wire);
    rendered.time = GetSeconds(wire);
    rendered.waiting = GetSeconds(wire);
    rendered.dropped_samples = wire.Get<base::quantity::SampleTotal>();
    rendered.rays.camera = wire.Get<contract::pass::RayCount>();
    rendered.rays.bounce = wire.Get<contract::pass::RayCount>();
    rendered.rays.shadow = wire.Get<contract::pass::RayCount>();
  }
  device.waiting = GetSeconds(wire);
  return device;
}

}  // namespace

void PutFigures(WireWriter& out, const RenderNodeFigures& figures) {
  out.Put(figures.frame);
  out.Put<std::uint8_t>(figures.load.has_value() ? 1 : 0);
  if (figures.load.has_value()) {
    PutLoad(out, *figures.load);
  }
  PutOptionalDuration(out, figures.compile);
  PutSync(out, figures.sync);
  PutDuration(out, figures.commit);
  out.Put<std::uint64_t>(figures.devices.size());
  for (const DeviceFigures& device : figures.devices) {
    PutDevice(out, device);
  }
  PutDuration(out, figures.film_wait);
  PutOptionalBytes(out, figures.send_buffer_ceiling);
  PutDuration(out, figures.time);
  PutBytes(out, figures.peak_rss_bytes);
  PutBytes(out, figures.rss_bytes);
  PutBytes(out, figures.uncounted_bytes);
  PutSystem(out, figures.system);
  out.Put(figures.scene_file_system.kind);
  out.PutString(figures.scene_file_system.type);
}

RenderNodeFigures GetFigures(WireReader& wire) {
  RenderNodeFigures figures;
  figures.frame = wire.Get<base::quantity::FrameIndex>();
  const auto has_load = wire.Get<std::uint8_t>();
  if (has_load > 1) {
    wire.Fail();
  } else if (has_load == 1) {
    figures.load = GetLoad(wire);
  }
  figures.compile = GetOptionalSeconds(wire);
  figures.sync = GetSync(wire);
  figures.commit = GetSeconds(wire);
  const std::uint64_t devices = wire.GetCount(kDeviceFiguresBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    figures.devices.push_back(GetDevice(wire));
  }
  figures.film_wait = GetSeconds(wire);
  figures.send_buffer_ceiling = GetOptionalBytes(wire);
  figures.time = GetSeconds(wire);
  figures.peak_rss_bytes = GetBytes(wire);
  figures.rss_bytes = GetBytes(wire);
  figures.uncounted_bytes = GetBytes(wire);
  figures.system = GetSystem(wire);
  figures.scene_file_system.kind =
      wire.GetEnum(base::machine::FileSystemKind::kOtherMount);
  figures.scene_file_system.type = wire.GetString();
  return figures;
}

void PutKinds(WireWriter& out, const contract::metric::HeldByKind& held) {
  for (const base::quantity::Bytes kind : held.bytes) {
    PutBytes(out, kind);
  }
}

contract::metric::HeldByKind GetKinds(WireReader& wire) {
  contract::metric::HeldByKind held;
  for (base::quantity::Bytes& kind : held.bytes) {
    kind = GetBytes(wire);
  }
  return held;
}

}  // namespace umbra::network::protocol::internal
