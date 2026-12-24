// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The debug lines of loading the stage and of the sync. Each phase, a part of
// the work that umbra times, writes one info line with its total time
// (include/umbra/base/diagnostic/progress.h). These lines say where that time
// went. They are written only when the log is at debug level. Here is a sample
// of them. The dicing line is one line, shown wrapped:
//
//   layers: 3 layers, 1.2 MiB on disk (1 with no file)
//   load: blocked on IO 312 ms; 1,204 major faults, 41 MiB read, 0 B written
//   sync: 1,180 meshes (31 diced), 40 materials, 12 lights, 1 camera
//   sync work: meshes 77.1 s, materials 2.40 s, lights 12 ms, cameras 1 ms
//   dicing: 31 meshes, 35.90 s of work in 35.90 s, 36.20 s of CPU,
//           412,800 → 18.4M triangles
//   host copies: 1.2 GiB: points 410 MiB, indices 520 MiB, ...
//
// The figures are those of the frame's statistics
// (include/umbra/contract/metric/frame_statistics.h). The levels and number
// formats are those of docs/adr/0023-phases-are-timed-and-reported.md.
//
// The sync's work. Hydra syncs prims on many threads at once. The work of the
// meshes is the time of each mesh's sync, summed over all of them. So the
// meshes above may have 77.1 s of work in a sync that took 40 s on the clock.
// The line says "work" for that reason.
//
// The dicing line. Dicing cuts a smooth surface into triangles
// (include/umbra/render/frontend/subdivision/dicing.h). The line shows whether
// the machine's cores shared that work. It gives three times: the work, the
// wall time from the first dicing's start to the last one's end, and the CPU
// time that the process used meanwhile. In the sample:
//
// - the work is as long as the wall time, so the 31 meshes were diced one at a
//   time;
// - the CPU time is about as long too, so each mesh was diced on one thread.
//
// include/umbra/render/frontend/delegate/sync_counter.h explains these times.

#pragma once

#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// How many layers, or files, the stage is made of, their bytes on disk, and how
// many of them have no file of their own.
[[nodiscard]] std::string LayersLine(
    const contract::metric::LoadStatistics& load);

// The IO, the reading and writing of files, that loading the stage waited on
// and caused. The line gives the time that a thread stood still for IO, which
// is unknown when the kernel does not measure it for umbra's processes. It
// gives umbra's own major faults, the reads that had to wait for the disk, and
// the bytes read and written. include/umbra/base/machine/io_wait.h explains
// each figure.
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

// The bytes of the host copies, what the prims converted themselves into, in
// total and by kind (include/umbra/render/frontend/scene/host_copy.h).
[[nodiscard]] std::string HostCopiesLine(
    const contract::metric::SyncStatistics& sync);

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
