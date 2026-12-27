// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of include/umbra/device/pipeline/device.h: the
// defaults of a Device's optional members, and its live figures.

#include "umbra/device/pipeline/device.h"

#include <chrono>
#include <cstddef>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/render/backend/guiding/field_arrays.h"

namespace umbra::device::pipeline {

Device::~Device() = default;

void Device::Guide(
    const render::backend::guiding::FieldArrays* UMBRA_NULLABLE /*field*/) {}

contract::metric::CommitFigures Device::last_commit() const { return {}; }

base::machine::LiveFigures Device::live() const {
  base::machine::LiveFigures figures = HardwareFigures();
  figures.waited = waits_.Total(std::chrono::steady_clock::now());
  return figures;
}

base::machine::LiveFigures Device::HardwareFigures() const { return {}; }

}  // namespace umbra::device::pipeline
