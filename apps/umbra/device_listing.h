// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra shows of its devices, the parts of the machine that a render runs
// on (docs/adr/0004-render-devices.md). A device is a group of CPU cores with
// their own memory, or a GPU (include/umbra/device/pipeline/device.h).
//
// There are three texts:
//
// - the output of `umbra devices`, which lists every device with the hardware
//   behind it;
// - the same list for a program, from `umbra devices --json`: the names and
//   kinds of the devices, why umbra cannot use the other GPUs, and the
//   hardware behind each device;
// - the devices in the start block, the first lines of a render
//   (docs/adr/0002-cli-diagnostics-on-stderr.md).
//
// Here is `umbra devices` on a machine with one group of cores and one GPU:
//
//   cpu0  AMD Ryzen Threadripper PRO 3975WX
//         NUMA node 0: 32 cores, 64 threads, 128 GiB
//         L1d 32 KiB, L1i 32 KiB, L2 512 KiB per core, 64 B lines
//         L3 16 MiB per 4 cores, 128 MiB in 8 slices
//         AVX2, Embree AVX2, OSL batched 8
//   gpu0  NVIDIA GeForce RTX 5070 Ti (sm_120)
//         15.5 GiB, NUMA node 0
//         driver 615.71, CUDA 13.1, OptiX 9.1.0
//
// The listing shows the memory and the caches because the speed of a render
// depends on them. include/umbra/base/machine/cpu_topology.h explains NUMA
// nodes and caches.

#pragma once

#include <span>
#include <string>

#include "devices.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// The output of `umbra devices`, on stdout. It holds every device and the
// hardware behind it:
// - for a CPU node, its model, cores, threads, memory and caches. Then come
//   its vector ISA, the CPU's widest vector instructions, and those that the
//   libraries Embree and OSL use;
// - for a GPU, its name, compute capability, memory and NUMA node, and the
//   versions of the driver, CUDA and OptiX. The compute capability is the
//   generation of the GPU's processor, such as sm_120.
//
// A GPU that umbra cannot use is named "-", with the reason. The line
// "gpu   none" stands for no GPU at all. Each line ends with a newline.
[[nodiscard]] std::string FormatHardware(const Hardware& hardware);

// The object of `umbra devices --json`. It holds what the listing shows, but
// for the ISAs and the versions of CUDA and OptiX. Here it is broken to fit:
//
//   {"devices":[{"name":"cpu0","kind":"cpu"},{"name":"gpu0","kind":"gpu"}],
//    "unusable_gpus":[{"name":"NVIDIA GeForce RTX 4090",
//                      "reason":"older than sm_120"}],
//    "gpu_error":null,
//    "cpus":[{"name":"cpu0","model":"AMD EPYC 9354","numa_node":0,
//             "cores":32,"threads":64,"memory_bytes":137438953472,
//             "cache_line_bytes":64,
//             "core_groups":[{"cores":32,"caches":[
//                 {"name":"L1d","size_bytes":32768,
//                  "cores_per_instance":1,"instances":32},
//                 {"name":"L3","size_bytes":33554432,
//                  "cores_per_instance":8,"instances":4}]}]}],
//    "gpus":[{"name":"gpu0","ordinal":0,"product":"NVIDIA RTX PRO 6000",
//             "compute_capability":"12.0","memory_bytes":103079215104,
//             "numa_node":0,"usable":true,"reason":null},
//            {"name":null,"ordinal":1,"product":"NVIDIA GeForce RTX 4090",
//             "compute_capability":"8.9","memory_bytes":25757220864,
//             "numa_node":null,"usable":false,
//             "reason":"older than sm_120"}],
//    "driver":"580.82"}
//
// `devices` holds those that --devices can name, in the order of RenderDevices.
// `unusable_gpus` holds the GPUs that umbra cannot use. The name of one that
// the CUDA runtime cannot describe is "". `gpu_error` says why umbra could not
// look for GPUs, such as a missing driver, and is null when it could.
//
// `cpus` holds each CPU node, by node number. A cache's `cores_per_instance`
// is how many cores share one of it, and `instances` how many of it the core
// group has. A size that sysfs does not give is 0.
//
// `gpus` holds every GPU in CUDA order, usable or not. `name` is its device
// name, null for a GPU that umbra cannot use, which has a `reason` instead.
// `compute_capability` is "<major>.<minor>", as NVIDIA writes it. `numa_node`
// is null when the machine does not say. `driver` is the NVIDIA driver's
// version, null when it is unknown or umbra could not look for GPUs.
[[nodiscard]] base::bridge::json::Object HardwareObject(
    const Hardware& hardware);

// The lines of the start block, one per device in `chosen`. `umbra render` and
// `umbra join` show them under umbra's version:
//
//   "  cpu0  AMD Ryzen Threadripper PRO 3975WX, 64 threads"
//   "  gpu0  NVIDIA GeForce RTX 5070 Ti, 15.5 GiB"
[[nodiscard]] std::string FormatRenderDevices(
    const Hardware& hardware, std::span<const RenderDevice> chosen);

}  // namespace umbra::devices

UMBRA_ASSUME_NONNULL_END
