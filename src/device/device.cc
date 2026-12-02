// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of include/umbra/device/device.h and
// include/umbra/device/render_data.h: the defaults of a Device's optional
// members, and the count of a primvar's values.

#include "umbra/device/device.h"

#include <cstddef>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/render_data.h"
#include "umbra/device/worker_figures.h"

namespace umbra::device {

std::size_t Primvar::Count() const {
  // A primvar holds either floats or integers, `components` per value; a
  // primvar with no components holds no value.
  const std::size_t numbers = floats.size() + integers.size();
  return components == 0 ? 0 : numbers / components;
}

Device::~Device() = default;

CommitFigures Device::last_commit() const { return {}; }

std::vector<WorkerFigures> Device::last_commit_workers() const { return {}; }

RemoteWorkers* UMBRA_NULLABLE Device::remote_workers() { return nullptr; }

bool Device::IsRenderer() const { return true; }

bool Device::HasOwnFigures() const { return true; }

bool Device::CanCopyOnRequest() const { return true; }

}  // namespace umbra::device
