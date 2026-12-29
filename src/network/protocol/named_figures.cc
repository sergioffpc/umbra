// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's devices' live figures take their names. See
// named_figures.h.

#include "umbra/network/protocol/named_figures.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/network/protocol/protocol.h"

namespace umbra::network::protocol {

base::machine::NamedFigures NamedFiguresOf(
    const NodeDevice& device, const base::machine::LiveFigures& figures) {
  return {
      .device = device.name,
      .memory = device.kind == contract::metric::DeviceKind::kGpu
                    ? base::machine::DeviceMemory::kVram
                    : base::machine::DeviceMemory::kRam,
      .figures = figures,
  };
}

std::vector<base::machine::NamedFigures> NamedFiguresOf(
    std::span<const NodeDevice> devices,
    std::span<const base::machine::LiveFigures> figures) {
  std::vector<base::machine::NamedFigures> named;
  const std::size_t count = std::min(figures.size(), devices.size());
  named.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    named.push_back(NamedFiguresOf(devices.subspan(index).front(),
                                   figures.subspan(index).front()));
  }
  return named;
}

}  // namespace umbra::network::protocol
