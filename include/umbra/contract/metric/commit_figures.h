// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device counts of its own commit: the time of each part, the bytes it
// copied, and the memory it holds. This file owns what each figure means.
//
// The problem. A device is a CPU or a GPU that renders from its own copy of the
// scene (include/umbra/device/pipeline/device.h). Before each frame, a commit
// brings that copy up to date. When a commit is slow, or the memory runs out,
// one number for the whole commit does not say what in the scene to change.
//
// The three parts. A commit does three kinds of work, and each grows with
// something else:
//
// 1. It copies what changed in the scene into the device's memory. This grows
//    with the bytes that changed.
// 2. It updates the structures that find what a ray hits, one per mesh and per
//    light with a shape. Such a structure is a BLAS. The commit keeps it,
//    refits it or rebuilds it. This grows with the triangles of the meshes that
//    changed shape.
// 3. It rebuilds the one structure over the whole scene, the TLAS, at every
//    commit. This grows with the instances, the places where the scene puts a
//    mesh or a light.
//
// include/umbra/device/memory/accel_update.h explains BLASes, TLASes, refits
// and rebuilds.
//
// The solution. The device times parts 2 and 3, and the whole commit. The rest
// is the copy's time. For example, a commit takes 2.4 s, its BLASes 0.3 s and
// its TLAS 0.1 s:
//
//   │ copy_time, 2.0 s                       │ 0.3 s │0.1│
//   └─────────────── time(), 2.4 s ──────────────────────┘
//
// The copy is most of it. So the remedy is to change fewer bytes per frame, and
// not to use fewer triangles or instances.
//
// The memory. A device also counts the bytes it holds after the commit, by what
// they are for (MemoryKind). The kinds add up to held_bytes. A user whose GPU
// is full sees whether the points or the textures fill it. The first seven
// kinds are also those of the host copies, the scene on its way to the devices
// (HostCopyStatistics, include/umbra/contract/metric/frame_statistics.h). So
// one name means the same on both sides.
//
// Who counts, and who reads. Each device counts in its own memory, during its
// commit and never while it renders
// (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0013-devices-render-from-their-own-memory.md). The host reads the
// figures once the commit has returned, into the frame statistics. The code of
// the GPU device is a module that is built apart. The figures are plain data,
// so they cross into umbra as they are (include/umbra/device/gpu/module_abi.h).

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Is the tag of a device's bottom-level acceleration structures (BLASes):
// one for each prototype, a mesh that the device holds once, and one for each
// light with a shape.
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
  // The acceleration structures: the BLASes and the TLAS, and the memory that
  // building them takes. On a CPU they are Embree's. On a GPU they are OptiX's,
  // which calls a BLAS a GAS, and the TLAS an IAS.
  kStructures,
  // The device film, the image that the device computes, and the tables that
  // the samples are drawn and weighed with: the sampler's cache and the
  // spectral tables.
  kFilms,
  // The paths of light that the device is following, their queues, and what
  // launches them.
  kPaths,
  // The guiding field of the frame, which the device holds from the field's
  // arrival until the next commit
  // (include/umbra/render/backend/guiding/guiding_field.h).
  kGuiding,
};

// How many kinds there are: kGuiding is the last.
inline constexpr std::size_t kMemoryKinds = 12;
static_assert(std::to_underlying(MemoryKind::kGuiding) + 1 == kMemoryKinds);

// The name of each MemoryKind, by its value, as the report's keys give it
// with "_bytes" after it ("points_bytes").
inline constexpr std::array<std::string_view, kMemoryKinds> kMemoryKindNames = {
    "points",  "indices",  "primvars",   "instances", "materials", "lights",
    "cameras", "textures", "structures", "films",     "paths",     "guiding",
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

// How many kinds HeldText names: as many as a person reads in one line.
inline constexpr std::size_t kLargestKinds = 3;

// What took a device's memory, as a warning says it: the bytes `held` holds,
// of the device's `capacity` when it is known, then its largest kinds, at most
// kLargestKinds of them, largest first. The kinds that hold nothing are left
// out. For example:
//
//   14.1 GiB of its 16 GiB: textures 9.2 GiB, structures 3 GiB, points 1.1 GiB
//
// With no capacity, the text begins "14.1 GiB:". A device that holds nothing
// gives "0 B". The user reads it to learn what to cut, when a device runs out
// of memory at a commit.
[[nodiscard]] std::string HeldText(
    const HeldByKind& held, std::optional<base::quantity::Bytes> capacity);

// What a device's last commit did, as the device counted it. It is zeros
// before the first commit, and for a device that counts nothing. After a
// commit that ran out of memory, the bytes held are those the device held as
// it failed, before it dropped anything, and the rest is what the commit did
// until then.
struct CommitFigures {
  // The bytes the device's own allocations hold once the commit is done:
  // - on a CPU, what umbra allocates for the device, and what Embree does, as
  //   Embree's memory monitor tells it;
  // - on a GPU, the CUDA memory that umbra allocates.
  // The memory a library keeps for itself does not count, such as OptiX's
  // context. Nor does that of the machine's other processes.
  base::quantity::Bytes held_bytes{0};
  // held_bytes by kind. The kinds sum to held_bytes. A kind the device does
  // not hold is 0.
  HeldByKind held_by_kind;
  // The bytes the commit copied into the device's memory: the members of the
  // prims that changed. For a scene that did not change, there are almost none.
  base::quantity::Bytes copied_bytes{0};
  // The commit's whole time less the time of its BLASes and its TLAS. It covers
  // the copies, the waits for them, and the bookkeeping of ids.
  std::chrono::duration<double> copy_time{};
  // The BLASes the device holds after the commit that it neither refitted
  // nor rebuilt.
  StructureCount structures_kept;
  // The BLASes the commit refitted to points that moved.
  StructureCount structures_refit;
  // The BLASes the commit built anew: built for the first time, or rebuilt
  // for any of the reasons of device::memory::AccelUpdate.
  StructureCount structures_rebuilt;
  // The time the refits and the builds of the BLASes took, on the host's clock.
  // Those that run in parallel count once.
  std::chrono::duration<double> structures_time{};
  // The instances of the TLAS, of prototypes and of lights.
  TlasInstanceCount tlas_instances;
  // The time of the TLAS's build. On a CPU device it also covers the lists of
  // lights and colors that the commit makes next.
  std::chrono::duration<double> tlas_time{};

  // The commit's whole time: the sum of the three parts.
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
