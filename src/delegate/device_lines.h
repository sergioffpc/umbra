// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines that break a phase down by device, read from the frame
// statistics (include/umbra/render/frame_statistics.h), as
// docs/adr/0023-phases-are-timed-and-reported.md words them. The session
// logs them as the device component, once the phase's info line is done.
//
// The commit has one line per device:
//
//   commit cpu0: 1.2 GiB held, 310 MiB copied in 120 ms; 412 structures
//     kept, 3 refit, 1 rebuilt in 210 ms; top level 1,204 instances in 4 ms
//
// (one line): the bytes the device holds after it, what it copied and the
// time of the rest of the commit, its bottom-level structures and the time
// of their refits and builds, and its top level's instances and the time
// of its build. include/umbra/device/commit_figures.h says what each
// figure counts.

#ifndef UMBRA_DELEGATE_DEVICE_LINES_H_
#define UMBRA_DELEGATE_DEVICE_LINES_H_

#include <string>

#include "umbra/core/safety.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The debug line of `commit`, one device's commit.
[[nodiscard]] std::string DeviceCommitLine(
    const render::DeviceCommitStatistics& commit);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_DEVICE_LINES_H_
