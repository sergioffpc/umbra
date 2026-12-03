// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The JSON of the frame statistics (include/umbra/render/frame_statistics.h)
// and of the hints (include/umbra/render/hints.h), struct by struct, as the
// report of a render, `stats.jsonl`, writes them: one owner for each
// object, so that the report of a local render and the coordinator's,
// whose `render_nodes` hold each render node's raw figures in the same
// objects, cannot disagree. The README documents the report's schema; the
// line that holds these objects is its writer's (apps/umbra/stats_report.h,
// include/umbra/coordinator/frame_report.h).
//
// Sizes and counts are integers and times are seconds as numbers; a
// field's name gives its unit (`…_bytes`, `seconds`). A blocked time is
// null when the PSI of umbra's cgroup could not be read
// (include/umbra/core/io_wait.h).

#ifndef UMBRA_RENDER_REPORT_JSON_H_
#define UMBRA_RENDER_REPORT_JSON_H_

#include <optional>
#include <string>
#include <vector>

#include "umbra/core/io_wait.h"
#include "umbra/core/safety.h"
#include "umbra/ext/json/json.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/hints.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// `text`, or null when it is empty.
[[nodiscard]] ext::json::Value TextOrNull(const std::string& text);

// A phase's time, in seconds.
[[nodiscard]] ext::json::Value SecondsOf(PhaseTime time);

// The time a phase was blocked on IO, in seconds; null without PSI.
[[nodiscard]] ext::json::Value BlockedOf(const core::IoFigures& figures);

// A frame's time code: an integer when it is one (1001), else a number,
// and null for the default time.
[[nodiscard]] ext::json::Value TimeCodeOf(std::optional<double> frame);

// The array of `value_of` of each of `items`, in their order.
template <typename Item, typename ValueOf>
[[nodiscard]] ext::json::Value ArrayOf(const std::vector<Item>& items,
                                       const ValueOf& value_of) {
  ext::json::Array array;
  array.reserve(items.size());
  for (const Item& item : items) {
    array.push_back(value_of(item));
  }
  return array;
}

// The load of the stage: its time, its layers and the prims a render
// traverses, the layers' bytes on disk, and its IO.
[[nodiscard]] ext::json::Value LoadOf(const LoadStatistics& load);

// The sync: its time, the prims it counted, the triangles and bytes of the
// host copies, each type of prim's syncs, and the dicings.
[[nodiscard]] ext::json::Value SyncOf(const SyncStatistics& sync);

// One device's commit: its name, its whole time, and its figures (see
// include/umbra/device/commit_figures.h).
[[nodiscard]] ext::json::Value DeviceCommitOf(
    const DeviceCommitStatistics& device);

// One device's part of a product's render: its name, its passes, its time
// rendering and, of that, its time waiting for passes.
[[nodiscard]] ext::json::Value DeviceRenderOf(
    const DeviceRenderStatistics& device);

// A product's merge of its films: its time, the films merged and the bytes
// they hold.
[[nodiscard]] ext::json::Value MergeOf(const MergeStatistics& merge);

// A product's denoise: its time and where it ran.
[[nodiscard]] ext::json::Value DenoiseOf(const DenoiseStatistics& denoise);

// A product's write: its time, the file's bytes on disk, its vars and
// channels, how its pixels are compressed, and its IO.
[[nodiscard]] ext::json::Value WriteOf(const WriteStatistics& write);

// The checkpoints written while the frame rendered.
[[nodiscard]] ext::json::Value CheckpointsOf(
    const CheckpointStatistics& checkpoints);

// A hint the frame fired: its rule, the render node it is about when it is
// about one, the figures it read, its finding and its remedy.
[[nodiscard]] ext::json::Value HintOf(const Hint& hint);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_REPORT_JSON_H_
