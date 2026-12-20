// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of include/umbra/device/pipeline/device.h and
// include/umbra/contract/prim/primvar.h. They are the defaults of a Device's
// optional members, its live figures, and the count of a primvar's values.

#include "umbra/device/pipeline/device.h"

#include <chrono>
#include <cstddef>

#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/metric/commit_figures.h"

namespace umbra::device::pipeline {

Device::~Device() = default;

contract::metric::CommitFigures Device::last_commit() const { return {}; }

base::machine::LiveFigures Device::live() const {
  base::machine::LiveFigures figures = HardwareFigures();
  figures.waited = waits_.Total(std::chrono::steady_clock::now());
  return figures;
}

base::machine::LiveFigures Device::HardwareFigures() const { return {}; }

}  // namespace umbra::device::pipeline
