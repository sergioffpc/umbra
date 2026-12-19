// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines of loading the stage and of the sync. They are written
// from the figures that the frame's statistics hold
// (include/umbra/contract/metric/frame_statistics.h). Their levels and number
// formats are those of docs/adr/0023-phases-are-timed-and-reported.md. Each
// phase's info line is its progress line, and these lines break it down. The
// dicing line is one line, shown here wrapped:
//
//   layers: 3 layers, 1.2 MiB on disk (1 with no file)
//   load: blocked on IO 312 ms; 1,204 major faults, 41.0 MiB read, 0 B written
//   sync: 1,180 meshes (31 diced), 40 materials, 12 lights, 1 camera
//   sync work: meshes 77.1 s, materials 2.40 s, lights 12 ms, cameras 1 ms
//   dicing: 31 meshes, 35.90 s of work in 35.90 s, 36.20 s of CPU,
//           412,800 → 18.4M triangles
//   host copies: 1.2 GiB: points 410.2 MiB, indices 520.0 MiB, ...
//
// The sync's work is summed across Hydra's threads, so the line labels it as
// work. It is a sum of syncs that ran at once, not a span of the wall clock.
// The dicing line sets the dicings' work beside their wall time. The wall
// time runs from the first dicing's start to the last one's end. On a machine
// of many cores, work about equal to the wall time shows that the dicings ran
// one at a time. CPU time about equal to the wall time shows that too. It
// also shows that one mesh was refined on one thread
// (include/umbra/render/frontend/delegate/sync_counter.h).

#pragma once

#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// The bytes of the stage's layers on disk, and how many have no file.
[[nodiscard]] std::string LayersLine(
    const contract::metric::LoadStatistics& load);

// The IO that loading the stage waited on and caused
// (include/umbra/base/machine/io_wait.h). The line gives the blocked time,
// which is unknown without the PSI of umbra's cgroup. It gives umbra's own
// major faults, and the bytes read and written.
[[nodiscard]] std::string LoadIoLine(
    const contract::metric::LoadStatistics& load);

// The prims of each type that synced, in the order of kPrimTypeNames. The
// meshes come with how many were diced. Meshes, materials, lights and
// cameras always appear. Instancers, render settings and unsupported rprims
// appear when any synced.
[[nodiscard]] std::string SyncCountsLine(
    const contract::metric::SyncStatistics& sync);

// The work of each type of prim that synced, the most first.
[[nodiscard]] std::string SyncWorkLine(
    const contract::metric::SyncStatistics& sync);

// The meshes diced, their work, their wall and CPU time, and their
// triangles before and after dicing.
[[nodiscard]] std::string DicingLine(
    const contract::metric::DicingStatistics& dicing);

// The bytes of the host copies, in total and by kind.
[[nodiscard]] std::string HostCopiesLine(
    const contract::metric::SyncStatistics& sync);

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
