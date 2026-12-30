// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra check` prints (apps/umbra/commands/check.h): the text of its
// verdicts and its hints, or the same figures as one line of JSON.
//
// The text is the check's text (include/umbra/device/pipeline/memory_check.h),
// then each hint as the run's hints read (contract::metric::HintLine).
//
// The line of JSON, broken here to fit, with one group and no hint:
//
//   {"schema":1,"version":"0.7.0","commit":"0fcdbdb0...","scene":"shot010",
//    "settings":"final","frames":[1001],"fits":true,
//    "groups":[{"devices":["cpu0"],"kind":"cpu","capacity_bytes":68719476736,
//      "verdict":"fits","frame":0,"minimum_bytes":2048,"maximum_bytes":4096,
//      "too_many_bytes":0,"deciding_kind":null,
//      "tree":{"name":"/","kind":"stage","minimum_bytes":1024, ...,
//              "children":[...]},
//      "not_of_a_prim":{"name":"not of a prim", ...}}],
//    "hints":[]}
//
// - `frames` holds the time code of each frame checked, or null for the
//   default time. A group's `frame` and a node's `frame` are positions in it.
// - `verdict` is fits, does_not_fit, cannot_tell or no_capacity.
//   `capacity_bytes` is null when the devices know no capacity, and
//   `deciding_kind` names the kind that decides when they cannot tell.
// - A tree is the tree cut for a person (CutForDisplay). Each node has its
//   `name`, its `kind` (stage, placed, not_of_a_prim or rest), its
//   `minimum_bytes` and `maximum_bytes`, its bytes of each kind that holds any
//   in `kinds`, as `{"points":[minimum, maximum]}`, its `users`, `instances`,
//   `triangles` (null for no mesh), `folded` and `frame`, and its `children`.
// - A hint has its `rule`, its `devices`, its `finding`, its `remedy` and its
//   `figures`, by their names.
//
// The schema is 1. The line is for scripts, with no contract with penumbra.

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/device/pipeline/memory_check.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// How `umbra check` prints its figures.
enum class CheckOutput : std::uint8_t {
  // The text, for a person.
  kText,
  // One line of JSON, for scripts (--json).
  kJson,
};

// What `umbra check` found.
struct CheckReport {
  // The scene's file.
  std::string_view scene;
  // The name of the RenderSettings prim checked with.
  std::string_view settings;
  // The time code of each frame checked, or none for the default time.
  std::span<const std::optional<base::quantity::TimeCode>> times;
  // The name of each frame checked ("frame 1001").
  std::span<const std::string> names;
  // The groups of devices, with their verdicts and trees.
  std::span<const device::pipeline::DeviceGroup> groups;
  // The hints of the check.
  std::span<const contract::metric::Hint> hints;
};

// Prints `report` on stdout as `output` says. Returns kExitSuccess, or
// kExitFailure with the error reported when the line of JSON fails to
// serialize.
[[nodiscard]] int PrintCheck(const CheckReport& report, CheckOutput output);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
