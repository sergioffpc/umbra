// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Turns the figures of a frame into JSON, the text format of the report that
// umbra writes for each frame (`stats.<frame>.json`).
//
// The problem. The report holds the same kinds of figures in several places.
// Each render node has an entry of its own, with its load, its sync and its
// devices' commits. The coordinator node adds its writes and its checkpoints. A
// script that compares them needs one name and one unit for each figure,
// wherever it stands.
//
// The solution. Each struct of the frame statistics
// (include/umbra/contract/metric/frame_statistics.h), and a hint
// (include/umbra/contract/metric/hints.h), has one function here that makes its
// JSON object. Everything that writes the struct calls that function. For
// example, a checkpoint of 64 KiB written in 4 s begins
//
//   {"seconds":4.0,"bytes":65536,"blocked_seconds":3.0, ...
//
// The values. Sizes and counts are integers, and times are seconds, as numbers.
// A field's name gives its unit (`…_bytes`, `seconds`). A figure that umbra
// could not measure is null, and never 0. A 0 says that umbra measured, and
// found none. Three kinds of figure may be null
// (include/umbra/base/machine/io_wait.h):
//
// - a blocked time, when the kernel does not give the pressure stall
//   information (PSI) of umbra's cgroup;
// - the network bytes, when the machine has no NFS or SMB mount;
// - a sampled time, when the wait sampler has no source.
//
// apps/umbra/diagnostics.md documents the fields for the report's readers.
// include/umbra/coordinator/run/frame_report.h puts the objects together, and
// apps/umbra/stats_report.h writes the file.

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
