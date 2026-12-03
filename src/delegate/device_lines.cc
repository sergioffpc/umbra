// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the debug lines of each device are worded. See
// src/delegate/device_lines.h for what they say.
//
// Sizes, times and counts follow the formats of
// include/umbra/core/number_format.h, as every line of the log does.

#include "device_lines.h"

#include <format>
#include <string>
#include <string_view>

#include "umbra/core/number_format.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/worker_figures.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {

std::string DeviceCommitLine(const render::DeviceCommitStatistics& commit) {
  const device::CommitFigures& figures = commit.figures;
  return std::format(
      "commit {}: {} held, {} copied in {}; {} structures kept, {} refit, {} "
      "rebuilt in {}; top level {} instances in {}",
      commit.name, core::FormatBytes(figures.held_bytes),
      core::FormatBytes(figures.copied_bytes),
      core::FormatDuration(figures.copy_time),
      core::FormatCount(figures.structures_kept),
      core::FormatCount(figures.structures_refit),
      core::FormatCount(figures.structures_rebuilt),
      core::FormatDuration(figures.structures_time),
      core::FormatCount(figures.top_level_instances),
      core::FormatDuration(figures.top_level_time));
}

std::string WorkerCommitLine(const device::WorkerFigures& worker) {
  return std::format("commit {}: sent {} in {}; worker {}", worker.name,
                     core::FormatBytes(worker.sent_bytes),
                     core::FormatDuration(worker.network),
                     core::FormatDuration(worker.work));
}

std::string WorkerRenderLine(std::string_view file,
                             const device::WorkerFigures& worker) {
  return std::format(
      "render {} {}: {} passes, worker {}; sent {}, received {} in {}", file,
      worker.name, core::FormatCount(worker.passes),
      core::FormatDuration(worker.work), core::FormatBytes(worker.sent_bytes),
      core::FormatBytes(worker.received_bytes),
      core::FormatDuration(worker.network));
}

}  // namespace umbra::delegate::internal
