// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of include/umbra/device/pipeline/device.h: the
// defaults of a Device's optional members, and its live figures.

#include "umbra/device/pipeline/device.h"

#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/render/backend/guiding/field_arrays.h"

namespace umbra::device::pipeline {

Device::~Device() = default;

std::expected<std::optional<contract::metric::PhaseTime>, base::core::Error>
Device::CompilePrograms() {
  return std::nullopt;
}

std::expected<void, base::core::Error> Device::Guide(
    const render::backend::guiding::FieldArrays* UMBRA_NULLABLE /*field*/) {
  return {};
}

std::expected<std::vector<contract::pass::LightSample>, base::core::Error>
Device::Learn(const contract::product::FrameParameters& /*frame*/,
              const contract::film::PassBatch& /*passes*/,
              std::span<float> /*film*/) {
  return std::unexpected(base::core::Error(
      base::core::ErrorCode::kFailedPrecondition,
      std::format("{} keeps no light samples for path guiding", name())));
}

std::expected<MemoryEstimate, base::core::Error> Device::EstimateMemory(
    const contract::prim::ChangeSet& /*changes*/,
    std::span<const contract::product::FrameParameters> /*products*/) {
  return std::unexpected(
      base::core::Error(base::core::ErrorCode::kFailedPrecondition,
                        std::format("{} estimates no memory", name())));
}

contract::metric::CommitFigures Device::last_commit() const { return {}; }

base::machine::LiveFigures Device::live() const {
  base::machine::LiveFigures figures = HardwareFigures();
  figures.waited = waits_.Total(std::chrono::steady_clock::now());
  return figures;
}

base::machine::LiveFigures Device::HardwareFigures() const { return {}; }

}  // namespace umbra::device::pipeline
