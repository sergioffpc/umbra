// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the debug lines of each device are worded.
// src/render/frontend/session/device_lines.h says what each line is for.
//
// Sizes, times and counts follow the formats of
// include/umbra/base/diagnostic/number_format.h, as every line of the log does.

#include "device_lines.h"

#include <format>
#include <string>

#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::render::frontend::session {

std::string DeviceCommitLine(
    const contract::metric::DeviceCommitStatistics& commit) {
  const contract::metric::CommitFigures& figures = commit.figures;
  return std::format(
      "commit {}: {} held, {} copied in {}; {} structures kept, {} refit, {} "
      "rebuilt in {}; TLAS {} instances in {}",
      commit.name, figures.held_bytes, figures.copied_bytes,
      base::diagnostic::FormatDuration(figures.copy_time),
      base::diagnostic::FormatCount(figures.structures_kept),
      base::diagnostic::FormatCount(figures.structures_refit),
      base::diagnostic::FormatCount(figures.structures_rebuilt),
      base::diagnostic::FormatDuration(figures.structures_time),
      base::diagnostic::FormatCount(figures.tlas_instances),
      base::diagnostic::FormatDuration(figures.tlas_time));
}

}  // namespace umbra::render::frontend::session
