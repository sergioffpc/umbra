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
// The bytes a device holds are split by kind (MemoryKind). The first seven
// kinds are those of the host copies
// (include/umbra/contract/metric/frame_statistics.h, HostCopyStatistics). So
// the host and the devices name them alike. The kinds of a device sum to its
// held bytes.
//
// The device counts every figure in its own memory, during its commit, never
// while it renders (docs/adr/0003-no-allocations-on-the-hot-path.md). No
// device reads another's memory to count
// (docs/adr/0013-devices-render-from-their-own-memory.md). The figures are
// plain data, so they cross the GPU module's boundary as they are (see
// include/umbra/device/gpu/module_abi.h).

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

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

// What a device's held bytes hold. Each kind is an index into
// HeldByKind::bytes and kMemoryKindNames. The first seven kinds are those of
// HostCopyStatistics (include/umbra/contract/metric/frame_statistics.h),
// which owns what each holds. A device counts its own copies of the prims
// under them, and what it derives from them too.
enum class MemoryKind : std::uint8_t {
  // HostCopyStatistics::points.
  kPoints,
  // HostCopyStatistics::indices.
  kIndices,
  // HostCopyStatistics::primvars.
  kPrimvars,
  // HostCopyStatistics::instances, and the records a TLAS takes them from.
  kInstances,
  // HostCopyStatistics::materials, and what a render reads of them, such as
  // their base colors.
  kMaterials,
  // HostCopyStatistics::lights, and the emitters a render samples.
  kLights,
  // HostCopyStatistics::cameras.
  kCameras,
  // The textures.
  kTextures,
  // The acceleration structures: the BLASes and the TLAS, and their
  // scratch memory. They are Embree's BVHs on a CPU, OptiX's GASes and IAS
  // on a GPU.
  kStructures,
  // The film's planes, and the tables the samples are drawn and weighed
  // with: the sampler's cache and the spectral tables.
  kFilms,
  // The paths in flight and their queues, and what launches them.
  kPaths,
};

// How many kinds there are: kPaths is the last.
inline constexpr std::size_t kMemoryKinds = 11;
static_assert(std::to_underlying(MemoryKind::kPaths) + 1 == kMemoryKinds);

// The name of each MemoryKind, by its value, as the report's keys give it
// with "_bytes" after it ("points_bytes").
inline constexpr std::array<std::string_view, kMemoryKinds> kMemoryKindNames = {
    "points",  "indices",  "primvars",   "instances", "materials", "lights",
    "cameras", "textures", "structures", "films",     "paths",
};

// The bytes a device holds, by kind.
struct HeldByKind {
  // The bytes of each kind, by its MemoryKind's value.
  std::array<base::quantity::Bytes, kMemoryKinds> bytes{};

  // The bytes held of `kind`, to read or to write.
  [[nodiscard]] base::quantity::Bytes& at(MemoryKind kind) UMBRA_LIFETIMEBOUND {
    return bytes.at(static_cast<std::size_t>(kind));
  }
  [[nodiscard]] base::quantity::Bytes at(MemoryKind kind) const {
    return bytes.at(static_cast<std::size_t>(kind));
  }

  // Adds the bytes of each kind of `other` to the same kind's.
  HeldByKind& operator+=(const HeldByKind& other) {
    for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
      bytes.at(kind) += other.bytes.at(kind);
    }
    return *this;
  }

  // The bytes of every kind, summed.
  [[nodiscard]] base::quantity::Bytes total() const {
    base::quantity::Bytes sum{0};
    for (const base::quantity::Bytes kind : bytes) {
      sum += kind;
    }
    return sum;
  }
};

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
  // held_bytes by kind. The kinds sum to held_bytes. A kind the device does
  // not hold is 0.
  HeldByKind held_by_kind;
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
