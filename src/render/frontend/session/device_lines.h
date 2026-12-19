// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines that break a phase down by device. They are read from the
// frame statistics (include/umbra/contract/metric/frame_statistics.h), and
// worded as docs/adr/0023-phases-are-timed-and-reported.md says. The session
// logs them as the device component, once the phase's info line is done.
//
// The commit has one line per device, shown here wrapped:
//
//   commit cpu0: 1.2 GiB held, 310 MiB copied in 120 ms; 412 structures
//     kept, 3 refit, 1 rebuilt in 210 ms; TLAS 1,204 instances in 4 ms
//
// The line gives, in order:
//
// - the bytes that the device holds after the commit;
// - the bytes it copied, and the time of the rest of the commit;
// - its BLASes, and the time of their refits and builds;
// - its TLAS's instances, and the time of the TLAS build.
//
// include/umbra/contract/metric/commit_figures.h says what each figure counts.

#pragma once

#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// The debug line of `commit`, one device's commit.
[[nodiscard]] std::string DeviceCommitLine(
    const contract::metric::DeviceCommitStatistics& commit);

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
