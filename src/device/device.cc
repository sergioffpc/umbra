// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of include/umbra/device/device.h and
// include/umbra/device/primvar.h. They are the defaults of a Device's
// optional members, its live figures, and the count of a primvar's values.

#include "umbra/device/device.h"

#include <chrono>
#include <cstddef>

#include "umbra/core/live_devices.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/render_data.h"

namespace umbra::device {

std::size_t Primvar::Count() const {
  // A primvar holds either floats or integers, `components` per value. A
  // primvar with no components holds no value.
  const std::size_t numbers = floats.size() + integers.size();
  return components == 0 ? 0 : numbers / components;
}

Device::~Device() = default;

CommitFigures Device::last_commit() const { return {}; }

core::LiveFigures Device::live() const {
  core::LiveFigures figures = HardwareFigures();
  figures.waited = waits_.Total(std::chrono::steady_clock::now());
  return figures;
}

core::LiveFigures Device::HardwareFigures() const { return {}; }

}  // namespace umbra::device
