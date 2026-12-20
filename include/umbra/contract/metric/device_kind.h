// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The kinds of device, and the name each device goes by
// (docs/adr/0004-render-devices.md). A device is what a render runs on: the
// cores of one NUMA node, or one GPU. include/umbra/device/pipeline/device.h
// owns the theory of devices.
//
// This header is apart from the Device interface. A render node tells its
// coordinator node the name and the kind of each of its devices, and the
// coordinator node's report names each kind. A coordinator node has no devices
// (docs/adr/0035-only-the-render-node-renders.md). So the protocol and the
// coordinator node include the kinds without the interface.

#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// What a device runs on. A device's name starts with its kind.
enum class DeviceKind : std::uint8_t {
  // A NUMA node's cores, rendering from that node's memory (see
  // include/umbra/base/machine/cpu_topology.h).
  kCpu,
  // A GPU, rendering from its own memory.
  kGpu,
};

// The name of `kind`: "cpu" or "gpu". The names of its devices start with
// it, and the reports name the kind by it.
[[nodiscard]] constexpr std::string_view DeviceKindName(DeviceKind kind) {
  return kind == DeviceKind::kCpu ? "cpu" : "gpu";
}

// The name of the CPU device of NUMA node `node`: "cpu" and the node's
// number in sysfs.
[[nodiscard]] inline std::string DeviceName(base::identity::NumaNode node) {
  return std::format("{}{}", DeviceKindName(DeviceKind::kCpu), node);
}

// The name of the device of the GPU of CUDA ordinal `ordinal`: "gpu" and
// the ordinal.
[[nodiscard]] inline std::string DeviceName(
    base::identity::CudaOrdinal ordinal) {
  return std::format("{}{}", DeviceKindName(DeviceKind::kGpu), ordinal);
}

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
