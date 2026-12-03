// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines of loading the stage and of the sync, written from the
// figures the frame's statistics hold
// (include/umbra/render/frame_statistics.h), at the levels and in the
// number formats of docs/adr/0023-phases-are-timed-and-reported.md. Each
// phase's info line is its progress line; these break it down:
//
//   layers: 3 layers, 1.2 MiB on disk (1 with no file)
//   load: blocked on IO 312 ms; 1,204 major faults, 41.0 MiB read, 0 B written
//   sync: 1,180 meshes (31 diced), 40 materials, 12 lights, 1 camera
//   sync work: meshes 77.1 s, materials 2.40 s, lights 12 ms, cameras 1 ms
//   dicing: 31 meshes, 35.90 s of work in 35.90 s, 36.20 s of CPU,
//           412,800 → 18.4M triangles   (one line)
//   host copies: 1.2 GiB: points 410.2 MiB, indices 520.0 MiB, ...
//
// The sync's work is summed across Hydra's threads, so it is labelled as
// work: a sum of syncs that ran at once, not a span of the wall clock. The
// dicing's line sets its work beside its wall time, from the first dicing's
// start to the last one's end: work about equal to it on a machine of many
// cores shows the dicings ran one at a time, and so does CPU time about
// equal to it, which also shows one mesh refined on one thread
// (src/delegate/sync_counter.h).

#ifndef UMBRA_DELEGATE_SYNC_LINES_H_
#define UMBRA_DELEGATE_SYNC_LINES_H_

#include <string>

#include "umbra/core/safety.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The bytes of the stage's layers on disk, and how many have no file.
[[nodiscard]] std::string LayersLine(const render::LoadStatistics& load);

// The IO loading the stage waited on and caused: its blocked time, which is
// unknown without the PSI of umbra's cgroup, and umbra's own major faults
// and bytes read and written (include/umbra/core/io_wait.h).
[[nodiscard]] std::string LoadIoLine(const render::LoadStatistics& load);

// The prims of each type that synced, in the order of kPrimTypeNames, the
// meshes with how many were diced: meshes, materials, lights and cameras
// always, the instancers, render settings and unsupported rprims when any
// synced.
[[nodiscard]] std::string SyncCountsLine(const render::SyncStatistics& sync);

// The work of each type of prim that synced, the most first.
[[nodiscard]] std::string SyncWorkLine(const render::SyncStatistics& sync);

// The meshes diced, their work, wall and CPU time, and their triangles
// before and after.
[[nodiscard]] std::string DicingLine(const render::DicingStatistics& dicing);

// The bytes of the host copies, in all and by kind.
[[nodiscard]] std::string HostCopiesLine(const render::SyncStatistics& sync);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_SYNC_LINES_H_
