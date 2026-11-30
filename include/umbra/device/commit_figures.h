// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device counts of its own commit: the memory its allocations hold
// after it, what it copied into that memory, what it did to its
// acceleration structures and how long each part took
// (docs/adr/0023-phases-are-timed-and-reported.md). The render delegate
// reads them once the device's commit has returned, into the frame
// statistics (include/umbra/delegate/frame_statistics.h). This file owns
// what each figure means.
//
// A commit copies the change set into the device's memory, then updates
// its acceleration structures: one per prototype and per light with a
// shape, the bottom levels, each kept, refitted or rebuilt as
// include/umbra/device/accel_update.h decides, then the top level that
// instances them, rebuilt at every commit. Each part has a cost of its own,
// and calls for its own remedy: bytes copied cost bandwidth, rebuilds cost
// O(n log n) in a prototype's triangles, and the top level grows with the
// instances. The figures say which part a commit spent its time on.
//
// Every figure is counted by the device in its own memory during its
// commit, never while it renders
// (docs/adr/0003-no-allocations-on-the-hot-path.md), and no device reads
// another's to count (docs/adr/0013-devices-render-from-their-own-memory.md).
// They are plain data, so they cross the GPU module's boundary as they are (see
// include/umbra/device/gpu/module_abi.h).

#ifndef UMBRA_DEVICE_COMMIT_FIGURES_H_
#define UMBRA_DEVICE_COMMIT_FIGURES_H_

#include <chrono>
#include <cstdint>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a device's last commit did, as the device counted it; zeros before
// its first commit, and for a device that counts nothing.
struct CommitFigures {
  // The bytes the device's own allocations hold once the commit is done:
  // its copies of the prims, its acceleration structures and its film,
  // those a library allocates for it included (Embree's, through its
  // memory monitor; the CUDA memory umbra allocates on a GPU). Not the
  // memory a library keeps for itself, such as OptiX's context, and no
  // system-wide figure, which would depend on the other processes of the
  // machine.
  std::uint64_t held_bytes = 0;
  // The bytes the commit copied or uploaded into the device's memory: the
  // members of the prims that changed, which an unchanged scene leaves at
  // almost none.
  std::uint64_t copied_bytes = 0;
  // The time of the rest of the commit: the commit's whole time less that
  // of its structures and its top level, so its copies, its uploads and
  // the waits for them, and its bookkeeping of ids.
  std::chrono::duration<double> copy_time{};
  // The bottom-level structures the device holds after the commit that it
  // neither refitted nor rebuilt.
  std::uint64_t structures_kept = 0;
  // Those it refitted to new points.
  std::uint64_t structures_refit = 0;
  // Those it built anew: built for the first time or rebuilt, for any of
  // the reasons of device::AccelUpdate.
  std::uint64_t structures_rebuilt = 0;
  // The time the refits and the builds took, on the host's clock: those
  // that run in parallel count once.
  std::chrono::duration<double> structures_time{};
  // The instances of the top level, of prototypes and of lights.
  std::uint64_t top_level_instances = 0;
  // The time of the top level's build.
  std::chrono::duration<double> top_level_time{};

  // The commit's whole time: its copies', its structures' and its top
  // level's, which add up to it.
  [[nodiscard]] std::chrono::duration<double> time() const {
    return copy_time + structures_time + top_level_time;
  }

  // Sets copy_time to what `total`, the commit's whole time on the host's
  // clock, leaves once structures_time and top_level_time are counted, so
  // that time() gives `total` back.
  void SetTotalTime(std::chrono::duration<double> total) {
    copy_time = total - structures_time - top_level_time;
  }
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_COMMIT_FIGURES_H_
