// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device takes in what changed. Before a frame renders, every device
// receives a change set: the prims added, updated and removed since the last
// one (include/umbra/contract/prim/change_set.h). The device brings what it
// holds up to date with it. That is a commit
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// A commit has three parts:
//
// 1. The device copies the prims added, and what changed of the prims updated,
//    into its own memory (src/device/cpu/copies.h).
// 2. It brings its BVHs up to date, one for each prototype and each light with
//    a shape. A BVH is a tree of boxes over the geometry, with which a ray
//    finds quickly what it meets. Where a prim changed, the device keeps its
//    tree, refits it or builds it anew, as
//    include/umbra/device/memory/accel_update.h decides.
// 3. It builds the TLAS anew, the one tree over every instance in the world
//    (src/device/cpu/trace.h). Any instance may have moved, and building it
//    costs little beside the others.
//
// For example, one mesh of a scene moves its points, and another gets a new
// material. The device copies the points of the first and the materials of the
// second. It refits or rebuilds the first one's BVH, and keeps every other.
// Then it builds the TLAS.
//
// The commit counts what it did and how long each part took
// (include/umbra/contract/metric/commit_figures.h).

#pragma once

#include <embree4/rtcore_device.h>

#include <string_view>

#include "bvh.h"
#include "copies.h"
#include "held.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Applies `changes` to `held`, with Embree's `device`. It runs on the arena of
// the calling thread. It counts into `figures` what it copied and built, and
// how long each part took, but not the bytes held (CountHeld). It logs what it
// built, as the device `name`.
//
// It fails:
// - with kInternal, when an id of `changes` does not apply to what `held` holds
//   (memory::ApplyIds);
// - with Embree's error, when Embree cannot build a BVH (see Status).
//
// `figures` are then incomplete, and `held` is changed in part.
[[nodiscard]] Status Commit(Held& held,
                            const contract::prim::ChangeSet& changes,
                            RTCDevice device, std::string_view name,
                            contract::metric::CommitFigures& figures);

// Returns the bytes of the record of a prototype that holds `copy`, by kind:
// each storage of the copy under its kind. The materials of a prototype are
// the indices of its material networks, as the host copies count them. Its
// record and its path count with its indices.
[[nodiscard]] contract::metric::HeldByKind PrototypeBytes(
    const PrototypeCopy& copy);

// Returns the bytes of the record of a light whose copy is `copy`, with
// `storage` bytes in the copy's storage, by kind. A light's instances count as
// instances, as the host copies count them. The rest of its copy and its
// record count as lights. Only the sizes of the copy's arrays count, so an
// estimate passes the light that it measures in place of its copy.
[[nodiscard]] contract::metric::HeldByKind LightBytes(
    const contract::prim::Light& copy, base::quantity::Bytes storage);

// Returns the bytes of the copies and records `held` holds, and of its
// TLAS's placements, by kind. That is what the device allocates itself,
// besides its film, its paths and what Embree allocates for it.
[[nodiscard]] contract::metric::HeldByKind CountHeld(const Held& held);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
