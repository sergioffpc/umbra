// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The kinds of device, and the name each device goes by
// (docs/adr/0004-render-devices.md). A device is what a render runs on: the
// cores of one NUMA node, or one GPU. include/umbra/device/pipeline/device.h
// explains devices.
//
// The names. The user names devices on the command line, as in
// `--devices=gpu0`, and reads the same names in the log and the reports. So a
// name has to say which device of the machine it is. It is the device's kind,
// then the number that the system gives it. For example, a machine with two
// NUMA nodes and one GPU has the devices cpu0, cpu1 and gpu0. A name is unique
// on its machine only: two machines may each have a gpu0. So a report that
// covers several machines names the render node too.
//
// One kind per run. A run renders on CPU devices or on GPU devices, and never
// on both (docs/adr/0088-a-product-renders-in-a-short-sweep-and-a-long-one.md).
// The two do not render quite alike, for example at the edge of a curve. A
// frame that both rendered could show a seam, and an animation could flicker.
// So the kind belongs to the run, as its scene does. A render node has one kind
// too, and takes no part in a run of the other kind.
//
// Why a header of its own. A render node tells its coordinator node the name
// and the kind of each of its devices, and the coordinator node reports them. A
// coordinator node has no devices
// (docs/adr/0035-only-the-render-node-renders.md). With the kinds here, the
// protocol and the coordinator node include them without the interface that
// devices implement.

#pragma once

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// What a device runs on.
enum class DeviceKind : std::uint8_t {
  // A NUMA node's cores, rendering from that node's memory (see
  // include/umbra/base/machine/cpu_topology.h).
  kCpu,
  // A GPU, rendering from its own memory.
  kGpu,
};

// The name of `kind`, as the reports write it: "cpu" or "gpu".
[[nodiscard]] constexpr std::string_view DeviceKindName(DeviceKind kind) {
  return kind == DeviceKind::kCpu ? "cpu" : "gpu";
}

// The kind that `name` names, as DeviceKindName writes it. None for any other
// text.
[[nodiscard]] constexpr std::optional<DeviceKind> DeviceKindOfName(
    std::string_view name) {
  for (const DeviceKind kind : {DeviceKind::kCpu, DeviceKind::kGpu}) {
    if (name == DeviceKindName(kind)) {
      return kind;
    }
  }
  return std::nullopt;
}

// The name of `kind` in a sentence, as in "GPU devices": "CPU" or "GPU".
[[nodiscard]] constexpr std::string_view DeviceKindLabel(DeviceKind kind) {
  return kind == DeviceKind::kCpu ? "CPU" : "GPU";
}

// The name of the CPU device of NUMA node `node`: "cpu" and the node's number,
// as Linux gives it in sysfs.
[[nodiscard]] inline std::string DeviceName(base::identity::NumaNode node) {
  return std::format("{}{}", DeviceKindName(DeviceKind::kCpu), node);
}

// The name of the GPU device of CUDA ordinal `ordinal`: "gpu" and the ordinal,
// the number that CUDA gives the GPU.
[[nodiscard]] inline std::string DeviceName(
    base::identity::CudaOrdinal ordinal) {
  return std::format("{}{}", DeviceKindName(DeviceKind::kGpu), ordinal);
}

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
