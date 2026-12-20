// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device counts of its own commit
// (docs/adr/0023-phases-are-timed-and-reported.md). The figures give the
// memory the device's allocations hold after the commit, and what the commit
// copied into that memory. They give what the commit did to the
// acceleration structures, and how long each part took. The render delegate
// reads them into the frame statistics once the device's commit has returned
// (include/umbra/contract/metric/frame_statistics.h). This file owns what each
// figure means.
//
// A commit has three parts:
// 1. It copies the change set into the device's memory.
// 2. It updates the BLASes, one per prototype and per light with a shape.
//    Each is kept, refitted or rebuilt, as
//    include/umbra/device/memory/accel_update.h decides.
// 3. It rebuilds the TLAS that instances the BLASes, at every commit.
//
// Each part has a cost of its own, and calls for its own remedy. Bytes
// copied cost bandwidth. A rebuild costs O(n log n) in a prototype's
// triangles. The TLAS grows with the instances. The figures say which part
// a commit spent its time on.
//
// The device counts every figure in its own memory, during its commit, never
// while it renders (docs/adr/0003-no-allocations-on-the-hot-path.md). No
// device reads another's memory to count
// (docs/adr/0013-devices-render-from-their-own-memory.md). The figures are
// plain data, so they cross the GPU module's boundary as they are (see
// include/umbra/device/gpu/module_abi.h).

#pragma once

#include <chrono>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Is the tag of a device's bottom-level acceleration structures (BLASes):
// one for each prototype's geometry and each light's shape.
struct Structure {
  using Rep = std::uint64_t;
};

// Is the tag of the instances of a top-level acceleration structure (TLAS):
// each places a BLAS in the world.
struct TlasInstance {
  using Rep = std::uint64_t;
};

// How many BLASes there are.
using StructureCount = base::quantity::Count<Structure>;
// How many instances a TLAS holds.
using TlasInstanceCount = base::quantity::Count<TlasInstance>;

// What a device's last commit did, as the device counted it. It is zeros
// before the first commit, and for a device that counts nothing.
struct CommitFigures {
  // The bytes the device's own allocations hold once the commit is done.
  // They hold its copies of the prims, its acceleration structures and its
  // film. They include what a library allocates for the device: Embree's,
  // through its memory monitor, and the CUDA memory umbra allocates on a
  // GPU. They exclude the memory a library keeps for itself, such as
  // OptiX's context. The figure is not system-wide, since that would depend
  // on the machine's other processes.
  base::quantity::Bytes held_bytes{0};
  // The bytes the commit copied or uploaded into the device's memory: the
  // members of the prims that changed. An unchanged scene leaves it at
  // almost none.
  base::quantity::Bytes copied_bytes{0};
  // The time of the rest of the commit: its whole time less the time of its
  // structures and its TLAS. It covers the copies, the uploads, the waits
  // for them, and the bookkeeping of ids.
  std::chrono::duration<double> copy_time{};
  // The BLASes the device holds after the commit that it neither refitted
  // nor rebuilt.
  StructureCount structures_kept;
  // The BLASes the commit refitted to new points.
  StructureCount structures_refit;
  // The BLASes the commit built anew: built for the first time, or rebuilt
  // for any of the reasons of device::memory::AccelUpdate.
  StructureCount structures_rebuilt;
  // The time the refits and the builds took, on the host's clock. Those
  // that run in parallel count once.
  std::chrono::duration<double> structures_time{};
  // The instances of the TLAS, of prototypes and of lights.
  TlasInstanceCount tlas_instances;
  // The time of the TLAS's build.
  std::chrono::duration<double> tlas_time{};

  // The commit's whole time: the sum of its copy, structure and TLAS
  // times.
  [[nodiscard]] std::chrono::duration<double> time() const {
    return copy_time + structures_time + tlas_time;
  }

  // Sets copy_time to what is left of `total`, the commit's whole time on
  // the host's clock, once structures_time and tlas_time are taken out. So
  // time() gives `total` back.
  void SetTotalTime(std::chrono::duration<double> total) {
    copy_time = total - structures_time - tlas_time;
  }
};

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
