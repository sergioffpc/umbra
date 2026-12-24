// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines that break a phase down by device. The phase writes one info
// line for all the devices together
// (include/umbra/base/diagnostic/progress.h). These lines show which device
// took the time, and for what. They are written only when the log is at debug
// level, under its component device.
// docs/adr/0023-phases-are-timed-and-reported.md gives their wording.
//
// The commit, in which each device takes over what changed in the scene, has
// one line per device, shown here wrapped:
//
//   commit cpu0: 1.2 GiB held, 310 MiB copied in 120 ms; 412 structures
//     kept, 3 refit, 1 rebuilt in 210 ms; TLAS 1,204 instances in 4 ms
//
// The line follows the parts of a commit:
//
// 1. The device's memory. It holds 1.2 GiB after the commit.
// 2. The copy. The device copied 310 MiB. The time beside it is that of all the
//    commit but the parts below.
// 3. The structures. Each mesh has a tree of boxes around its triangles, in
//    which a ray finds what it meets, and so has each light with a shape
//    (include/umbra/device/memory/accel_update.h). The device kept 412 as they
//    were. It fitted the boxes of 3 to points that moved, and built 1 anew.
// 4. The TLAS. It is one more such tree, over all the places where the scene
//    puts a mesh or a light: 1,204 instances. Every commit builds it anew.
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
