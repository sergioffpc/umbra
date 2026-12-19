// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines of each device are worded here.
// src/render/frontend/session/device_lines.h says what they say.
//
// Sizes, times and counts follow the formats of
// include/umbra/base/diagnostic/number_format.h, as every line of the log does.

#include "device_lines.h"

#include <format>
#include <string>

#include "umbra/base/diagnostic/number_format.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::render::frontend::session {

std::string DeviceCommitLine(
    const contract::metric::DeviceCommitStatistics& commit) {
  const contract::metric::CommitFigures& figures = commit.figures;
  return std::format(
      "commit {}: {} held, {} copied in {}; {} structures kept, {} refit, {} "
      "rebuilt in {}; TLAS {} instances in {}",
      commit.name, base::diagnostic::FormatBytes(figures.held_bytes),
      base::diagnostic::FormatBytes(figures.copied_bytes),
      base::diagnostic::FormatDuration(figures.copy_time),
      base::diagnostic::FormatCount(figures.structures_kept),
      base::diagnostic::FormatCount(figures.structures_refit),
      base::diagnostic::FormatCount(figures.structures_rebuilt),
      base::diagnostic::FormatDuration(figures.structures_time),
      base::diagnostic::FormatCount(figures.tlas_instances),
      base::diagnostic::FormatDuration(figures.tlas_time));
}

}  // namespace umbra::render::frontend::session
