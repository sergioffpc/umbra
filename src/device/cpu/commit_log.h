// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device logs of each prim of a commit, as the device component
// at trace level: the BVHs it built, refitted, rebuilt and dropped, and its
// top level. The figures of the whole commit, which the render delegate
// logs at debug, are in include/umbra/device/commit_figures.h.
//
// It says, per prototype, whether its BVH was built, kept, refitted (and how
// many refits in a row) or rebuilt and why, as
// include/umbra/device/accel_update.h decides, and how many instances the
// top level holds; see src/device/cpu/trace.h for the two levels.

#ifndef UMBRA_DEVICE_CPU_COMMIT_LOG_H_
#define UMBRA_DEVICE_CPU_COMMIT_LOG_H_

#include <span>
#include <string_view>

#include "held.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Logs, as the device `name`, the BVH of each prototype of `removed` that
// `held` holds, which the commit drops.
void LogDropped(std::string_view name, const Held& held,
                std::span<const device::PrototypeId> removed);

// Logs, as the device `name`, what the commit of `changes` built into
// `held`: each prototype and shaped light added or updated, and the top
// level. Costs nothing past one check when trace logging of the device
// component is off.
void LogCommit(std::string_view name, const Held& held,
               const device::ChangeSet& changes);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_COMMIT_LOG_H_
