// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How RenderNodeFigures is written and read
// (src/network/protocol/figures_wire.h). The figures go struct by struct,
// member by member. The order is that of
// include/umbra/network/protocol/render_node_figures.h, and of the frame
// statistics' structs that the figures hold. Three kinds of member take a shape
// of their own:
//
// - An optional is a byte, then the value when the byte is 1. The byte is
//   0 for an optional with no value.
// - A time is its seconds, as a double.
// - A count of passes takes 64 bits.
// - A file system is its kind, a byte, then its type.

#include "figures_wire.h"

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "wire.h"

namespace umbra::network::protocol::internal {
namespace {

// The fewest bytes of a device's figures: its name's length, its fit, its
// commit's nine numbers, its products' count and its waiting.
constexpr std::uint64_t kDeviceFiguresBytes =
    std::uint64_t{8} + 1 + (std::uint64_t{9} * 8) + 8 + 8;
// The bytes of a device's render of a product: its passes, its batches,
// three times and its samples dropped.
constexpr std::uint64_t kProductFiguresBytes = std::uint64_t{6} * 8;

// A time of the figures, as its seconds.
void PutTime(WireWriter& out, std::chrono::duration<double> time) {
  out.Put(time.count());
}

std::chrono::duration<double> GetTime(WireReader& wire) {
  return std::chrono::duration<double>(wire.Get<double>());
}

// An optional time.
void PutOptionalTime(WireWriter& out,
                     const std::optional<std::chrono::duration<double>>& time) {
  PutOptional(out, time.has_value() ? std::optional(time->count())
                                    : std::optional<double>());
}

std::optional<std::chrono::duration<double>> GetOptionalTime(WireReader& wire) {
  const std::optional<double> seconds = GetOptional<double>(wire);
  return seconds.has_value()
             ? std::optional(std::chrono::duration<double>(*seconds))
             : std::nullopt;
}

void PutIo(WireWriter& out, const base::machine::IoFigures& figures) {
  PutOptionalTime(out, figures.blocked);
  out.Put(figures.major_faults);
  out.Put(figures.read_bytes);
  out.Put(figures.written_bytes);
  PutOptional(out, figures.network_read_bytes);
  PutOptional(out, figures.network_written_bytes);
  PutOptionalTime(out, figures.sampled_disk_blocked);
  PutOptionalTime(out, figures.sampled_network_blocked);
}

base::machine::IoFigures GetIo(WireReader& wire) {
  base::machine::IoFigures figures;
  figures.blocked = GetOptionalTime(wire);
  figures.major_faults = wire.Get<std::uint64_t>();
  figures.read_bytes = wire.Get<std::uint64_t>();
  figures.written_bytes = wire.Get<std::uint64_t>();
  figures.network_read_bytes = GetOptional<std::uint64_t>(wire);
  figures.network_written_bytes = GetOptional<std::uint64_t>(wire);
  figures.sampled_disk_blocked = GetOptionalTime(wire);
  figures.sampled_network_blocked = GetOptionalTime(wire);
  return figures;
}

void PutLoad(WireWriter& out, const contract::metric::LoadStatistics& load) {
  PutTime(out, load.time);
  out.Put(load.layers);
  out.Put(load.prims);
  out.Put(load.layer_bytes);
  out.Put(load.fileless_layers);
  PutIo(out, load.io);
}

contract::metric::LoadStatistics GetLoad(WireReader& wire) {
  contract::metric::LoadStatistics load;
  load.time = GetTime(wire);
  load.layers = wire.Get<std::uint64_t>();
  load.prims = wire.Get<std::uint64_t>();
  load.layer_bytes = wire.Get<std::uint64_t>();
  load.fileless_layers = wire.Get<std::uint64_t>();
  load.io = GetIo(wire);
  return load;
}

void PutSync(WireWriter& out, const contract::metric::SyncStatistics& sync) {
  PutTime(out, sync.time);
  out.Put(sync.prims);
  out.Put(sync.triangles);
  out.Put(sync.host_copy_bytes);
  const contract::metric::HostCopyStatistics& copies = sync.host_copies;
  for (const std::uint64_t bytes : {
           copies.points,
           copies.indices,
           copies.primvars,
           copies.instances,
           copies.materials,
           copies.lights,
           copies.cameras,
       }) {
    out.Put(bytes);
  }
  for (const contract::metric::PrimSyncStatistics& type : sync.prim_types) {
    out.Put(type.prims);
    PutTime(out, type.work);
  }
  const contract::metric::DicingStatistics& dicing = sync.dicing;
  out.Put(dicing.meshes);
  PutTime(out, dicing.work);
  PutTime(out, dicing.wall);
  PutTime(out, dicing.cpu);
  out.Put(dicing.cage_triangles);
  out.Put(dicing.triangles);
}

contract::metric::SyncStatistics GetSync(WireReader& wire) {
  contract::metric::SyncStatistics sync;
  sync.time = GetTime(wire);
  sync.prims = wire.Get<std::uint64_t>();
  sync.triangles = wire.Get<std::uint64_t>();
  sync.host_copy_bytes = wire.Get<std::uint64_t>();
  contract::metric::HostCopyStatistics& copies = sync.host_copies;
  for (std::uint64_t* const bytes : {
           &copies.points,
           &copies.indices,
           &copies.primvars,
           &copies.instances,
           &copies.materials,
           &copies.lights,
           &copies.cameras,
       }) {
    *bytes = wire.Get<std::uint64_t>();
  }
  for (contract::metric::PrimSyncStatistics& type : sync.prim_types) {
    type.prims = wire.Get<std::uint64_t>();
    type.work = GetTime(wire);
  }
  contract::metric::DicingStatistics& dicing = sync.dicing;
  dicing.meshes = wire.Get<std::uint64_t>();
  dicing.work = GetTime(wire);
  dicing.wall = GetTime(wire);
  dicing.cpu = GetTime(wire);
  dicing.cage_triangles = wire.Get<std::uint64_t>();
  dicing.triangles = wire.Get<std::uint64_t>();
  return sync;
}

void PutCommit(WireWriter& out, const contract::metric::CommitFigures& commit) {
  out.Put(commit.held_bytes);
  out.Put(commit.copied_bytes);
  PutTime(out, commit.copy_time);
  out.Put(commit.structures_kept);
  out.Put(commit.structures_refit);
  out.Put(commit.structures_rebuilt);
  PutTime(out, commit.structures_time);
  out.Put(commit.tlas_instances);
  PutTime(out, commit.tlas_time);
}

contract::metric::CommitFigures GetCommit(WireReader& wire) {
  contract::metric::CommitFigures commit;
  commit.held_bytes = wire.Get<std::uint64_t>();
  commit.copied_bytes = wire.Get<std::uint64_t>();
  commit.copy_time = GetTime(wire);
  commit.structures_kept = wire.Get<std::uint64_t>();
  commit.structures_refit = wire.Get<std::uint64_t>();
  commit.structures_rebuilt = wire.Get<std::uint64_t>();
  commit.structures_time = GetTime(wire);
  commit.tlas_instances = wire.Get<std::uint64_t>();
  commit.tlas_time = GetTime(wire);
  return commit;
}

void PutSystem(WireWriter& out, const base::machine::SystemFigures& system) {
  out.Put(system.major_faults);
  PutOptionalTime(out, system.memory_stalled);
  PutOptional(out, system.memory_limit);
  out.Put(system.memory_limit_reached);
  PutOptional(out, system.cpu_limit);
  PutTime(out, system.throttled);
  out.Put(system.cpus);
  PutOptionalTime(out, system.cpu_pressure);
  PutOptionalTime(out, system.cpu_usage);
}

base::machine::SystemFigures GetSystem(WireReader& wire) {
  base::machine::SystemFigures system;
  system.major_faults = wire.Get<std::uint64_t>();
  system.memory_stalled = GetOptionalTime(wire);
  system.memory_limit = GetOptional<std::uint64_t>(wire);
  system.memory_limit_reached = wire.Get<std::uint64_t>();
  system.cpu_limit = GetOptional<double>(wire);
  system.throttled = GetTime(wire);
  system.cpus = wire.Get<std::uint64_t>();
  system.cpu_pressure = GetOptionalTime(wire);
  system.cpu_usage = GetOptionalTime(wire);
  return system;
}

// Writes `device` into `out`, as GetDevice reads it.
void PutDevice(WireWriter& out, const DeviceFigures& device) {
  out.PutString(device.name);
  out.Put(device.fit);
  PutCommit(out, device.commit);
  out.Put<std::uint64_t>(device.products.size());
  for (const DeviceProductFigures& product : device.products) {
    out.PutPasses(product.passes);
    out.PutPasses(product.batches);
    PutTime(out, product.batch_time);
    PutTime(out, product.time);
    PutTime(out, product.waiting);
    out.Put(product.dropped_samples);
  }
  PutTime(out, device.waiting);
}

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
    rendered.batches = wire.GetPasses();
    rendered.batch_time = GetTime(wire);
    rendered.time = GetTime(wire);
    rendered.waiting = GetTime(wire);
    rendered.dropped_samples = wire.Get<std::uint64_t>();
  }
  device.waiting = GetTime(wire);
  return device;
}

}  // namespace

void PutFigures(WireWriter& out, const RenderNodeFigures& figures) {
  out.Put(figures.frame);
  out.Put<std::uint8_t>(figures.load.has_value() ? 1 : 0);
  if (figures.load.has_value()) {
    PutLoad(out, *figures.load);
  }
  PutSync(out, figures.sync);
  PutTime(out, figures.commit);
  out.Put<std::uint64_t>(figures.devices.size());
  for (const DeviceFigures& device : figures.devices) {
    PutDevice(out, device);
  }
  PutTime(out, figures.film_wait);
  PutOptional(out, figures.send_buffer_ceiling);
  PutTime(out, figures.time);
  out.Put(figures.peak_rss_bytes);
  PutSystem(out, figures.system);
  out.Put(figures.scene_file_system.kind);
  out.PutString(figures.scene_file_system.type);
}

RenderNodeFigures GetFigures(WireReader& wire) {
  RenderNodeFigures figures;
  figures.frame = wire.Get<std::uint32_t>();
  const auto has_load = wire.Get<std::uint8_t>();
  if (has_load > 1) {
    wire.Fail();
  } else if (has_load == 1) {
    figures.load = GetLoad(wire);
  }
  figures.sync = GetSync(wire);
  figures.commit = GetTime(wire);
  const std::uint64_t devices = wire.GetCount(kDeviceFiguresBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    figures.devices.push_back(GetDevice(wire));
  }
  figures.film_wait = GetTime(wire);
  figures.send_buffer_ceiling = GetOptional<std::uint64_t>(wire);
  figures.time = GetTime(wire);
  figures.peak_rss_bytes = wire.Get<std::uint64_t>();
  figures.system = GetSystem(wire);
  figures.scene_file_system.kind =
      wire.GetEnum(base::machine::FileSystemKind::kOtherMount);
  figures.scene_file_system.type = wire.GetString();
  return figures;
}

}  // namespace umbra::network::protocol::internal
