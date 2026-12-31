// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats --compare` writes one figure of two runs: the new run's
// value, then the base's, then how much it changed.
//
//   26.70 s (was 30.10 s, −11%)
//
// The change is in percent of the base's value. It is left out when there is
// none to give: when the base's value is zero, or when both values read alike.
// What a comparison shows, and which of its figures it marks, is in
// apps/umbra/stats_compare.h.

#pragma once

#include <string>
#include <string_view>

#include "stats_fields.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The change from `was` to `now`, as a whole percentage with its sign:
// "+10%", "−11%", or "0%". Empty when `was` is zero, since no percentage of
// zero gives `now`.
[[nodiscard]] std::string Change(double now, double was);

// "<now> (was <was>, <change>)". The change is left out when there is none,
// or when both values show alike: "0 ms (was 0 ms)".
[[nodiscard]] std::string Was(std::string_view now, std::string_view was,
                              std::string_view change);

// Two times compared: "26.70 s (was 30.10 s, −11%)".
[[nodiscard]] std::string DurationsCompared(Seconds now, Seconds was);

// A time of waiting, and whether it is marked.
struct Wait {
  // The time.
  Seconds time{};
  // Whether it deserves attention.
  Attention attention = Attention::kNormal;
};

// Two times of waiting compared, as DurationsCompared does, each with its own
// mark as `lines` draws it.
[[nodiscard]] std::string WaitsCompared(const Lines& lines, const Wait& now,
                                        const Wait& was);

// Two sizes compared: "1.1 GiB (was 1 GiB, +10%)".
[[nodiscard]] std::string SizesCompared(base::quantity::Bytes now,
                                        base::quantity::Bytes was);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
