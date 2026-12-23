// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device commits a change set
// (docs/adr/0013-devices-render-from-their-own-memory.md). The device
// applies the change set's ids to what it holds. It copies the prims added
// and updated. It builds, refits or rebuilds their BVHs. It rebuilds its
// TLAS.
//
// A change set names the prims added, updated and removed by id (see
// include/umbra/contract/prim/change_set.h). Whether a prototype's BVH is kept,
// refitted or rebuilt follows include/umbra/device/memory/accel_update.h. The
// TLAS is always rebuilt. It is cheap beside the BLASes, and any placement may
// have changed. See src/device/cpu/trace.h for the two levels, and
// include/umbra/contract/metric/commit_figures.h for what a commit counts.

#pragma once

#include <embree4/rtcore_device.h>

#include <string_view>

#include "bvh.h"
#include "held.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Applies `changes` to `held`, with Embree's `device`, on the calling
// thread's arena. It counts into `figures` what it copied and built, and how
// long each took. It counts all but the bytes held. It logs what it built,
// as the device `name`.
//
// It fails with kInternal when an id of `changes` does not apply to what
// `held` holds (memory::ApplyIds). It fails with Embree's error when Embree
// cannot build a BVH (see Status). `figures` are then incomplete.
[[nodiscard]] Status Commit(Held& held,
                            const contract::prim::ChangeSet& changes,
                            RTCDevice device, std::string_view name,
                            contract::metric::CommitFigures& figures);

// Returns the bytes of the copies and records `held` holds, and of its
// TLAS's placements, by kind. That is what the device allocates itself,
// besides its film, its paths and what Embree allocates for it. A light's
// copy counts whole under lights, its instances included.
[[nodiscard]] contract::metric::HeldByKind HeldBytes(const Held& held);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
