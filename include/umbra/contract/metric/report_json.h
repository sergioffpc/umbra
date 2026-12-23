// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The JSON of the frame statistics
// (include/umbra/contract/metric/frame_statistics.h) and of the hints
// (include/umbra/contract/metric/hints.h), struct by struct. The report of a
// render, `stats.<frame>.json`, writes these objects. Each object has one owner
// function here. So the coordinator node's own figures cannot disagree with its
// `render_nodes`, which hold each render node's raw figures in the same
// objects.
//
// apps/umbra/diagnostics.md documents the report's schema. The report's
// writer owns the line that holds these objects (apps/umbra/stats_report.h,
// include/umbra/coordinator/run/frame_report.h).
//
// Sizes and counts are integers, and times are seconds as numbers. A
// field's name gives its unit (`…_bytes`, `seconds`). A blocked time is
// null when the PSI of umbra's cgroup could not be read, and the network
// bytes when the machine has no NFS or SMB mount. A sampled time is null
// when the wait sampler has no source (include/umbra/base/machine/io_wait.h).

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Returns `text`, or null when `text` is empty.
[[nodiscard]] base::bridge::json::Value TextOrNull(const std::string& text);

// Returns a phase's time as a number of seconds.
[[nodiscard]] base::bridge::json::Value SecondsOf(PhaseTime time);

// Returns `size` as its number of bytes, or null without it.
[[nodiscard]] base::bridge::json::Value BytesOrNull(
    std::optional<base::quantity::Bytes> size);

// Returns the time a phase was blocked on IO, in seconds. Null without PSI.
[[nodiscard]] base::bridge::json::Value BlockedOf(
    const base::machine::IoFigures& figures);

// Returns a frame's time code: an integer when it is one (1001), else a
// number. Null for the default time.
[[nodiscard]] base::bridge::json::Value TimeCodeOf(
    std::optional<base::quantity::TimeCode> time_code);

// Returns the array of `value_of` applied to each of `items`, in their
// order.
template <typename Item, typename ValueOf>
[[nodiscard]] base::bridge::json::Value ArrayOf(const std::vector<Item>& items,
                                                const ValueOf& value_of) {
  base::bridge::json::Array array;
  array.reserve(items.size());
  for (const Item& item : items) {
    array.push_back(value_of(item));
  }
  return array;
}

// Returns the load of the stage: its time, its layers, and the prims a
// render traverses. Then the layers' bytes on disk, the layers backed by no
// file, and the load's IO.
[[nodiscard]] base::bridge::json::Value LoadOf(const LoadStatistics& load);

// Returns the sync: its time, the prims it counted, and the triangles and
// bytes of the host copies. Then each type of prim's syncs, and the
// dicings.
[[nodiscard]] base::bridge::json::Value SyncOf(const SyncStatistics& sync);

// Returns one device's commit: its name, its whole time, and its figures
// (include/umbra/contract/metric/commit_figures.h). Its held bytes by kind
// go in `held_by_kind`, each as "<kind>_bytes".
[[nodiscard]] base::bridge::json::Value DeviceCommitOf(
    const DeviceCommitStatistics& device);

// Returns a product's denoise: its time and the device it ran on.
[[nodiscard]] base::bridge::json::Value DenoiseOf(
    const DenoiseStatistics& denoise);

// Returns a product's write: its time, the file's bytes on disk, its vars
// and channels, and how its pixels are compressed. Then the write's IO.
[[nodiscard]] base::bridge::json::Value WriteOf(const WriteStatistics& write);

// Returns a checkpoint's write: its time and the file's bytes on disk, then
// the write's IO, as WriteOf gives a product's.
[[nodiscard]] base::bridge::json::Value CheckpointOf(
    const CheckpointWriteStatistics& checkpoint);

// Returns a hint that the frame fired: its rule, and the render node and
// device it is about when there are any. Then the figures it read, its finding
// and its remedy.
[[nodiscard]] base::bridge::json::Value HintOf(const Hint& hint);

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
