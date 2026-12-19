// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device logs of each prim of a commit, as the device component
// at trace level. It logs the BVHs it built, refitted, rebuilt and dropped,
// and its TLAS. The render delegate logs the figures of the whole commit at
// debug level (include/umbra/contract/metric/commit_figures.h).
//
// Per prototype, the log says what happened to the BVH, as
// include/umbra/device/memory/accel_update.h decides:
//
// - built;
// - kept;
// - refitted, with how many refits in a row;
// - rebuilt, and why.
//
// It also says how many instances the TLAS holds. See
// src/device/cpu/trace.h for the two levels.

#pragma once

#include <span>
#include <string_view>

#include "held.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Logs, as the device `name`, the BVH of each prototype of `removed` that
// `held` holds. The commit drops these BVHs.
void LogDropped(std::string_view name, const Held& held,
                std::span<const contract::prim::PrototypeId> removed);

// Logs, as the device `name`, what the commit of `changes` built into
// `held`. It logs each prototype and shaped light added or updated, and the
// TLAS. It costs nothing past one check when trace logging of the device
// component is off.
void LogCommit(std::string_view name, const Held& held,
               const contract::prim::ChangeSet& changes);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
