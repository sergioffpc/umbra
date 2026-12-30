// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app formats its devices as text. See device_listing.h.
//
// 1. Each CPU node gets these lines:
//    a. a name line, "cpu0  <model>";
//    b. a line with its NUMA node, cores, threads and memory;
//    c. its cache lines;
//    d. a line with the CPU's vector ISA, Embree's ISA and OSL's batch width,
//       the number of points that OSL shades at once.
//
//    When every core of the node is alike, one line shows the caches that each
//    core has to itself, and one line shows each shared cache. When the node
//    mixes kinds of cores, each kind gets one line with all its caches.
// 2. Each usable GPU gets these lines:
//    a. a name line with its compute capability (sm_XY);
//    b. a line with its memory and NUMA node;
//    c. a line with the driver, CUDA and OptiX versions.
//
//    An unusable GPU gets one line, named "-", with the reason.
// 3. The object for programs has the devices of RenderDevices by name, and the
//    unusable GPUs with the reason of step 2. Then it has each CPU node with
//    its caches, each GPU with the same reason when it is unusable, and the
//    driver's version.
// 4. The start block gets one line per chosen device. The line holds a CPU
//    node's model and threads, or a GPU's name and memory.
//
// Every detail line is indented to the width of the name column.

#include "device_listing.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "devices.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/device_kind.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"

namespace umbra::devices {
namespace {

using ::umbra::base::machine::CacheLevel;
using ::umbra::base::machine::CacheType;
using ::umbra::base::machine::CoreGroup;
using ::umbra::base::machine::CpuNode;
using ::umbra::device::gpu::GpuDevice;
using ::umbra::device::gpu::GpuDevices;
using ::umbra::device::gpu::GpuUsability;

// The indent of a device's detail lines, which is the width of its name
// column.
constexpr std::string_view kIndent = "      ";

// The usual name of a cache ("L1d", "L1i", "L2"). It is the level, then d
// for a data cache, i for an instruction cache, or nothing for a unified
// cache.
std::string CacheName(const CacheLevel& cache) {
  switch (cache.type) {
    case CacheType::kData:
      return std::format("L{}d", std::to_underlying(cache.level));
    case CacheType::kInstruction:
      return std::format("L{}i", std::to_underlying(cache.level));
    case CacheType::kUnified:
      return std::format("L{}", std::to_underlying(cache.level));
  }
  return std::format("L{}", std::to_underlying(cache.level));
}

// A cache's name and size, "L2 512 KiB". The name stands alone when the
// size is unknown (CacheLevel::size_bytes), so it never reads as empty.
std::string NamedCache(const CacheLevel& cache) {
  if (cache.size_bytes == base::quantity::Bytes()) {
    return CacheName(cache);
  }
  return std::format("{} {}", CacheName(cache), cache.size_bytes);
}

// The caches that each core has to itself, or empty when there are none:
// "L1d 32 KiB, L2 512 KiB per core".
std::string PerCoreCaches(const CoreGroup& group) {
  std::string text;
  for (const CacheLevel& cache : group.caches) {
    if (cache.cores_per_instance == base::machine::CoreCount(1)) {
      std::format_to(std::back_inserter(text), "{}{}", text.empty() ? "" : ", ",
                     NamedCache(cache));
    }
  }
  return text.empty() ? text : text + " per core";
}

// A cache shared by several cores. A node may have several of them, each for
// some of its cores. They are its slices. The text takes three forms:
//
//   "L3 16 MiB per 4 cores, 128 MiB in 8 slices"   several slices
//   "L3 32 MiB shared by 8 cores"                  one slice
//   "L3 per 4 cores, 8 slices"                     size unknown
std::string SharedCache(const CacheLevel& cache) {
  if (cache.instances == base::machine::CacheInstanceCount(1)) {
    return std::format("{} shared by {} cores", NamedCache(cache),
                       cache.cores_per_instance);
  }
  if (cache.size_bytes == base::quantity::Bytes()) {
    return std::format("{} per {} cores, {} slices", CacheName(cache),
                       cache.cores_per_instance, cache.instances);
  }
  return std::format("{} per {} cores, {} in {} slices", NamedCache(cache),
                     cache.cores_per_instance,
                     cache.size_bytes * std::uint64_t{cache.instances.Value()},
                     cache.instances);
}

// The caches of `group` shared by more than one core, one SharedCache line
// each, in the order that the topology lists them.
std::vector<std::string> SharedCaches(const CoreGroup& group) {
  std::vector<std::string> lines;
  for (const CacheLevel& cache : group.caches) {
    if (cache.cores_per_instance > base::machine::CoreCount(1)) {
      lines.push_back(SharedCache(cache));
    }
  }
  return lines;
}

// The cache lines of a node whose cores are all alike: the per-core caches
// with the line size, then one line per shared cache.
void AppendUniformCaches(const CpuNode& node, std::string& text) {
  const CoreGroup& group = node.core_groups.front();
  std::string per_core = PerCoreCaches(group);
  if (node.cache_line_bytes > base::quantity::Bytes()) {
    std::format_to(std::back_inserter(per_core), "{}{} lines",
                   per_core.empty() ? "" : ", ", node.cache_line_bytes);
  }
  if (!per_core.empty()) {
    std::format_to(std::back_inserter(text), "{}{}\n", kIndent, per_core);
  }
  for (const std::string& shared : SharedCaches(group)) {
    std::format_to(std::back_inserter(text), "{}{}\n", kIndent, shared);
  }
}

// The cache lines of a node with groups of different cores: one line per
// group, "8 cores: L2 1 MiB per core; L3 96 MiB shared by 8 cores".
void AppendGroupedCaches(const CpuNode& node, std::string& text) {
  for (const CoreGroup& group : node.core_groups) {
    std::string line = PerCoreCaches(group);
    for (const std::string& shared : SharedCaches(group)) {
      line += (line.empty() ? "" : "; ") + shared;
    }
    std::format_to(std::back_inserter(text), "{}{} cores: {}\n", kIndent,
                   group.cores, line);
  }
}

// The name column: the name and the spaces up to the detail indent. A name
// wider than the indent gets one space.
std::string NameColumn(std::string_view name) {
  return std::format("{:<{}}", name, std::max(kIndent.size(), name.size() + 1));
}

// Appends the lines of the CPU node `node`. They give its name and model,
// its NUMA node with its cores, threads and memory, and its caches. The last
// line gives the ISAs, which `hardware` holds for every node alike.
void AppendCpu(const CpuNode& node, const Hardware& hardware,
               std::string& text) {
  std::format_to(std::back_inserter(text), "{}{}\n",
                 NameColumn(DeviceName(node.node)), node.model);
  std::format_to(std::back_inserter(text),
                 "{}NUMA node {}: {} cores, {} threads, {}\n", kIndent,
                 node.node, node.cores, node.threads, node.memory_bytes);
  if (node.core_groups.size() == 1) {
    AppendUniformCaches(node, text);
  } else {
    AppendGroupedCaches(node, text);
  }
  const std::string osl =
      hardware.osl_batch_width > 0
          ? std::format("OSL batched {}", hardware.osl_batch_width)
          : std::string("OSL scalar");
  std::format_to(std::back_inserter(text), "{}{}, Embree {}, {}\n", kIndent,
                 hardware.cpu_isa, hardware.embree_isa, osl);
}

// Why umbra cannot render on a GPU. Either its compute capability is below
// sm_120, or the CUDA runtime cannot read it, or OptiX cannot run on it. For
// OptiX, the reason is the module's OptiX error, which is the same for every
// GPU.
std::string UnusableReason(const GpuDevice& gpu, const GpuDevices& gpus) {
  switch (gpu.usability) {
    case GpuUsability::kTooOld:
      return "older than sm_120";
    case GpuUsability::kUnreadable:
      return "the CUDA runtime cannot describe it";
    case GpuUsability::kUsable:
    case GpuUsability::kNoOptix:
      break;
  }
  return gpus.optix_error;
}

// Appends the lines of `gpu`, one of `gpus`. `gpus` gives the driver, CUDA
// and OptiX versions. An unusable GPU has one line, and a usable GPU has
// three.
void AppendGpu(const GpuDevice& gpu, const GpuDevices& gpus,
               std::string& text) {
  // A GPU that the runtime cannot read has no name or compute capability.
  if (gpu.usability == GpuUsability::kUnreadable) {
    std::format_to(std::back_inserter(text), "{}device {}: not usable, {}\n",
                   NameColumn("-"), gpu.ordinal, UnusableReason(gpu, gpus));
    return;
  }
  if (gpu.usability != GpuUsability::kUsable) {
    std::format_to(std::back_inserter(text), "{}{} ({}): not usable, {}\n",
                   NameColumn("-"), gpu.name, gpu.capability,
                   UnusableReason(gpu, gpus));
    return;
  }
  std::format_to(std::back_inserter(text), "{}{} ({})\n",
                 NameColumn(DeviceName(gpu.ordinal)), gpu.name, gpu.capability);
  std::format_to(std::back_inserter(text), "{}{}", kIndent, gpu.memory_bytes);
  if (gpu.numa_node.has_value()) {
    std::format_to(std::back_inserter(text), ", NUMA node {}", *gpu.numa_node);
  }
  const std::string driver =
      gpus.driver_version.empty()
          ? std::string()
          : std::format("driver {}, ", gpus.driver_version);
  std::format_to(std::back_inserter(text), "\n{}{}CUDA {}, OptiX {}\n", kIndent,
                 driver, gpus.cuda_driver_version, gpus.optix_version);
}

// Appends the lines of every GPU, or one "gpu   none" line. That line gives
// the reason when the GPU module or the driver is missing.
void AppendGpus(const Hardware& hardware, std::string& text) {
  if (!hardware.gpus.has_value()) {
    std::format_to(std::back_inserter(text), "{}none: {}\n", NameColumn("gpu"),
                   hardware.gpus.error().message());
    return;
  }
  if (hardware.gpus->gpus.empty()) {
    std::format_to(std::back_inserter(text), "{}none\n", NameColumn("gpu"));
    return;
  }
  for (const GpuDevice& gpu : hardware.gpus->gpus) {
    AppendGpu(gpu, *hardware.gpus, text);
  }
}

// What the start block says of a device: the model and threads of a
// CPU node, or the name and memory of a GPU. Empty when `hardware` does not
// hold the device.
std::string DeviceSummary(const Hardware& hardware,
                          const RenderDevice& device) {
  if (const auto* const numa =
          std::get_if<base::identity::NumaNode>(&device.id)) {
    const auto node = std::ranges::find(hardware.cpus, *numa, &CpuNode::node);
    return node == hardware.cpus.end()
               ? std::string()
               : std::format("{}, {} threads", node->model, node->threads);
  }
  if (!hardware.gpus.has_value()) {
    return {};
  }
  const auto gpu = std::ranges::find(
      hardware.gpus->gpus, std::get<base::identity::CudaOrdinal>(device.id),
      &GpuDevice::ordinal);
  return gpu == hardware.gpus->gpus.end()
             ? std::string()
             : std::format("{}, {}", gpu->name, gpu->memory_bytes);
}

// The GPUs that umbra cannot use, each with its name and why, for
// HardwareObject.
base::bridge::json::Array UnusableGpus(const GpuDevices& gpus) {
  base::bridge::json::Array unusable;
  for (const GpuDevice& gpu : gpus.gpus) {
    if (gpu.usability == GpuUsability::kUsable) {
      continue;
    }
    unusable.emplace_back(base::bridge::json::Object{
        {.name = "name", .value = gpu.name},
        {.name = "reason", .value = UnusableReason(gpu, gpus)},
    });
  }
  return unusable;
}

// The caches of `group` for HardwareObject, in the order that the topology
// lists them.
base::bridge::json::Array CachesObject(const CoreGroup& group) {
  base::bridge::json::Array caches;
  for (const CacheLevel& cache : group.caches) {
    caches.emplace_back(base::bridge::json::Object{
        {.name = "name", .value = CacheName(cache)},
        {.name = "size_bytes", .value = cache.size_bytes},
        {.name = "cores_per_instance", .value = cache.cores_per_instance},
        {.name = "instances", .value = cache.instances},
    });
  }
  return caches;
}

// The CPU node `node` for HardwareObject: what the listing shows of it, but
// for the ISAs.
base::bridge::json::Object CpuObject(const CpuNode& node) {
  base::bridge::json::Array groups;
  for (const CoreGroup& group : node.core_groups) {
    groups.emplace_back(base::bridge::json::Object{
        {.name = "cores", .value = group.cores},
        {.name = "caches", .value = CachesObject(group)},
    });
  }
  return {
      {.name = "name", .value = DeviceName(node.node)},
      {.name = "model", .value = node.model},
      {.name = "numa_node", .value = std::to_underlying(node.node)},
      {.name = "cores", .value = node.cores},
      {.name = "threads", .value = node.threads},
      {.name = "memory_bytes", .value = node.memory_bytes},
      {.name = "cache_line_bytes", .value = node.cache_line_bytes},
      {.name = "core_groups", .value = std::move(groups)},
  };
}

// The GPU `gpu`, one of `gpus`, for HardwareObject. Only a usable GPU has a
// device name; another has the reason of UnusableReason.
base::bridge::json::Object GpuObject(const GpuDevice& gpu,
                                     const GpuDevices& gpus) {
  const bool usable = gpu.usability == GpuUsability::kUsable;
  return {
      {
          .name = "name",
          .value = usable ? base::bridge::json::Value(DeviceName(gpu.ordinal))
                          : base::bridge::json::Value(nullptr),
      },
      {.name = "ordinal", .value = std::to_underlying(gpu.ordinal)},
      {.name = "product", .value = gpu.name},
      {
          .name = "compute_capability",
          .value =
              std::format("{}.{}", gpu.capability.major, gpu.capability.minor),
      },
      {.name = "memory_bytes", .value = gpu.memory_bytes},
      {
          .name = "numa_node",
          .value = gpu.numa_node.has_value()
                       ? base::bridge::json::Value(
                             std::to_underlying(*gpu.numa_node))
                       : base::bridge::json::Value(nullptr),
      },
      {.name = "usable", .value = usable},
      {
          .name = "reason",
          .value = usable
                       ? base::bridge::json::Value(nullptr)
                       : base::bridge::json::Value(UnusableReason(gpu, gpus)),
      },
  };
}

// The devices that --devices can name, by name and kind, for HardwareObject.
base::bridge::json::Array DevicesObject(const Hardware& hardware) {
  base::bridge::json::Array devices;
  for (const RenderDevice& device : RenderDevices(hardware)) {
    devices.emplace_back(base::bridge::json::Object{
        {.name = "name", .value = device.name},
        {
            .name = "kind",
            .value =
                std::string(contract::metric::DeviceKindName(device.kind())),
        },
    });
  }
  return devices;
}

// Every GPU of `gpus` for HardwareObject, in CUDA order.
base::bridge::json::Array GpusObject(const GpuDevices& gpus) {
  base::bridge::json::Array objects;
  for (const GpuDevice& gpu : gpus.gpus) {
    objects.emplace_back(GpuObject(gpu, gpus));
  }
  return objects;
}

// The driver's version for HardwareObject, or null when it is unknown.
base::bridge::json::Value DriverValue(const GpuDevices& gpus) {
  return gpus.driver_version.empty()
             ? base::bridge::json::Value(nullptr)
             : base::bridge::json::Value(gpus.driver_version);
}

}  // namespace

std::string FormatHardware(const Hardware& hardware) {
  std::string text;
  for (const CpuNode& node : hardware.cpus) {
    AppendCpu(node, hardware, text);
  }
  AppendGpus(hardware, text);
  return text;
}

base::bridge::json::Object HardwareObject(const Hardware& hardware) {
  base::bridge::json::Array devices = DevicesObject(hardware);
  base::bridge::json::Array cpus;
  for (const CpuNode& node : hardware.cpus) {
    cpus.emplace_back(CpuObject(node));
  }
  if (!hardware.gpus.has_value()) {
    return {
        {.name = "devices", .value = std::move(devices)},
        {.name = "unusable_gpus", .value = base::bridge::json::Array{}},
        {
            .name = "gpu_error",
            .value = std::string(hardware.gpus.error().message()),
        },
        {.name = "cpus", .value = std::move(cpus)},
        {.name = "gpus", .value = base::bridge::json::Array{}},
        {.name = "driver", .value = nullptr},
    };
  }
  return {
      {.name = "devices", .value = std::move(devices)},
      {.name = "unusable_gpus", .value = UnusableGpus(*hardware.gpus)},
      {.name = "gpu_error", .value = nullptr},
      {.name = "cpus", .value = std::move(cpus)},
      {.name = "gpus", .value = GpusObject(*hardware.gpus)},
      {.name = "driver", .value = DriverValue(*hardware.gpus)},
  };
}

std::string FormatRenderDevices(const Hardware& hardware,
                                std::span<const RenderDevice> chosen) {
  std::string text;
  for (const RenderDevice& device : chosen) {
    std::format_to(std::back_inserter(text), "  {}{}\n",
                   NameColumn(device.name), DeviceSummary(hardware, device));
  }
  return text;
}

}  // namespace umbra::devices
