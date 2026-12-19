// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app formats its devices as text. See device_listing.h.
//
// 1. Each CPU node gets these lines:
//    a. a name line, "cpu0  <model>";
//    b. a line with its cores, threads and memory;
//    c. its cache lines;
//    d. a line with the CPU's vector ISA, Embree's ISA and OSL's batch
//       width.
//    The caches print per core and shared when every core of the node is
//    alike. They print per group of cores when the node mixes kinds of
//    cores.
// 2. Each usable GPU gets these lines:
//    a. a name line with its compute capability (sm_XY);
//    b. a line with its memory and NUMA node;
//    c. a line with the driver, CUDA and OptiX versions;
//    d. a line that says renders leave it out, when GPU devices cannot
//       render.
//    An unusable GPU gets one line, named "-", with the reason.
// 3. The render start block gets one line per chosen device. The line holds
//    a CPU node's model and threads, or a GPU's name and memory.
// Every detail line is indented to the width of the name column.

#include "device_listing.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "devices.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/identity.h"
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
      return std::format("L{}d", cache.level);
    case CacheType::kInstruction:
      return std::format("L{}i", cache.level);
    case CacheType::kUnified:
      return std::format("L{}", cache.level);
  }
  return std::format("L{}", cache.level);
}

// A cache's name and size, "L2 512.0 KiB". The name stands alone when the
// size is unknown (CacheLevel::size_bytes), so it never reads as empty.
std::string NamedCache(const CacheLevel& cache) {
  if (cache.size_bytes == 0) {
    return CacheName(cache);
  }
  return std::format("{} {}", CacheName(cache),
                     base::diagnostic::FormatBytes(cache.size_bytes));
}

// The caches that each core has to itself, or empty when there are none:
// "L1d 32.0 KiB, L2 512.0 KiB per core".
std::string PerCoreCaches(const CoreGroup& group) {
  std::string text;
  for (const CacheLevel& cache : group.caches) {
    if (cache.cores_per_instance == 1) {
      std::format_to(std::back_inserter(text), "{}{}", text.empty() ? "" : ", ",
                     NamedCache(cache));
    }
  }
  return text.empty() ? text : text + " per core";
}

// A cache shared by several cores. The text takes three forms:
//
//   "L3 16.0 MiB per 4 cores, 128.0 MiB in 8 slices"   several slices
//   "L3 32.0 MiB shared by 8 cores"                    one slice
//   "L3 per 4 cores, 8 slices"                         size unknown
std::string SharedCache(const CacheLevel& cache) {
  if (cache.instances == 1) {
    return std::format("{} shared by {} cores", NamedCache(cache),
                       cache.cores_per_instance);
  }
  if (cache.size_bytes == 0) {
    return std::format("{} per {} cores, {} slices", CacheName(cache),
                       cache.cores_per_instance, cache.instances);
  }
  return std::format(
      "{} per {} cores, {} in {} slices", NamedCache(cache),
      cache.cores_per_instance,
      base::diagnostic::FormatBytes(
          cache.size_bytes * static_cast<std::uint64_t>(cache.instances)),
      cache.instances);
}

// The caches of `group` shared by more than one core, one SharedCache line
// each, in the order that the topology lists them.
std::vector<std::string> SharedCaches(const CoreGroup& group) {
  std::vector<std::string> lines;
  for (const CacheLevel& cache : group.caches) {
    if (cache.cores_per_instance > 1) {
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
  if (node.cache_line_bytes > 0) {
    std::format_to(std::back_inserter(per_core), "{}{} B lines",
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
// group, "8 cores: L2 1.0 MiB per core; L3 96.0 MiB shared by 8 cores".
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
                 node.node, node.cores, node.threads,
                 base::diagnostic::FormatBytes(node.memory_bytes));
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

// A CUDA version written major.minor, such as "13.4" for 13040. CUDA
// encodes it as 1000 × major + 10 × minor.
std::string CudaVersion(int version) {
  constexpr int kMajor = 1000;
  constexpr int kMinor = 10;
  return std::format("{}.{}", version / kMajor, version % kMajor / kMinor);
}

// An OptiX version written major.minor.micro, such as "9.1.0" for 90100.
// OptiX encodes it as 10000 × major + 100 × minor + micro.
std::string OptixVersion(int version) {
  constexpr int kMajor = 10000;
  constexpr int kMinor = 100;
  return std::format("{}.{}.{}", version / kMajor, version / kMinor % kMinor,
                     version % kMinor);
}

// Appends the lines of `gpu`, one of `gpus`. `gpus` gives the driver, CUDA
// and OptiX versions. An unusable GPU has one line. A usable GPU has three,
// and one more that says renders leave it out.
void AppendGpu(const GpuDevice& gpu, const GpuDevices& gpus,
               std::string& text) {
  // A GPU that the runtime cannot read has no name or compute capability.
  if (gpu.usability == GpuUsability::kUnreadable) {
    std::format_to(std::back_inserter(text), "{}device {}: not usable, {}\n",
                   NameColumn("-"), gpu.ordinal, UnusableReason(gpu, gpus));
    return;
  }
  if (gpu.usability != GpuUsability::kUsable) {
    std::format_to(std::back_inserter(text), "{}{} (sm_{}{}): not usable, {}\n",
                   NameColumn("-"), gpu.name, gpu.sm_major, gpu.sm_minor,
                   UnusableReason(gpu, gpus));
    return;
  }
  std::format_to(std::back_inserter(text), "{}{} (sm_{}{})\n",
                 NameColumn(DeviceName(gpu.ordinal)), gpu.name, gpu.sm_major,
                 gpu.sm_minor);
  std::format_to(std::back_inserter(text), "{}{}", kIndent,
                 base::diagnostic::FormatBytes(gpu.memory_bytes));
  if (gpu.numa_node.has_value()) {
    std::format_to(std::back_inserter(text), ", NUMA node {}", *gpu.numa_node);
  }
  const std::string driver =
      gpus.driver_version.empty()
          ? std::string()
          : std::format("driver {}, ", gpus.driver_version);
  std::format_to(std::back_inserter(text), "\n{}{}CUDA {}, OptiX {}\n", kIndent,
                 driver, CudaVersion(gpus.cuda_driver_version),
                 OptixVersion(gpus.optix_version));
  if (!CanRender(DeviceKind::kGpu)) {
    std::format_to(std::back_inserter(text),
                   "{}left out of renders: it computes no light\n", kIndent);
  }
}

// Appends the lines of every GPU, or one "gpu  none" line. That line gives
// the reason when the module or the driver is missing.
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

// What a render start block says of a device: the model and threads of a
// CPU node, or the name and memory of a GPU. Empty when `hardware` does not
// hold the device.
std::string DeviceSummary(const Hardware& hardware,
                          const RenderDevice& device) {
  if (const auto* const numa =
          std::get_if<base::quantity::NumaNode>(&device.id)) {
    const auto node = std::ranges::find(hardware.cpus, *numa, &CpuNode::node);
    return node == hardware.cpus.end()
               ? std::string()
               : std::format("{}, {} threads", node->model, node->threads);
  }
  if (!hardware.gpus.has_value()) {
    return {};
  }
  const auto gpu = std::ranges::find(
      hardware.gpus->gpus, std::get<base::quantity::CudaOrdinal>(device.id),
      &GpuDevice::ordinal);
  return gpu == hardware.gpus->gpus.end()
             ? std::string()
             : std::format("{}, {}", gpu->name,
                           base::diagnostic::FormatBytes(gpu->memory_bytes));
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
