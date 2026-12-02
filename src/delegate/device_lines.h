// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines that break a phase down by device, read from the frame
// statistics (include/umbra/delegate/frame_statistics.h), as
// docs/adr/0023-phases-are-timed-and-reported.md words them, and which
// devices those statistics list by name. The session logs them as the
// device component, once the phase's info line is done.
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
//
// A remote worker has one line for the commit and one for each product's
// render:
//
//   commit render02: sent 3.4 GiB in 1.70 s; worker 1.40 s
//   render beauty.exr render02: 512 passes, worker 1 min 10 s; sent
//     12.0 KiB, received 47.5 MiB in 420 ms
//
// (one line each): the bytes that crossed its connections and their time,
// and its own work, on its machine; the render's also gives the passes its
// film averages. include/umbra/device/worker_figures.h says what each
// figure counts.

#ifndef UMBRA_DELEGATE_DEVICE_LINES_H_
#define UMBRA_DELEGATE_DEVICE_LINES_H_

#include <string>
#include <string_view>

#include "umbra/core/safety.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/device/device.h"
#include "umbra/device/worker_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// Whether the frame statistics list `device` by its name, among the devices
// of a commit, counted in its line, and of a product's render: when it
// renders and its figures are its own (device::Device::IsRenderer,
// device::Device::HasOwnFigures). A device that renders nothing is left
// out, so that the figures, a property of umbra's work alone, do not change
// with the log level that adds it; a device that stands for remote workers
// is too, its workers' figures listed apart, one per worker.
[[nodiscard]] inline bool IsListedByName(const device::Device& device) {
  return device.IsRenderer() && device.HasOwnFigures();
}

// The debug line of `commit`, one device's commit.
[[nodiscard]] std::string DeviceCommitLine(
    const DeviceCommitStatistics& commit);

// The debug line of `worker`'s part of the commit.
[[nodiscard]] std::string WorkerCommitLine(const device::WorkerFigures& worker);

// The debug line of `worker`'s part of the render of the product written
// to `file`.
[[nodiscard]] std::string WorkerRenderLine(std::string_view file,
                                           const device::WorkerFigures& worker);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_DEVICE_LINES_H_
