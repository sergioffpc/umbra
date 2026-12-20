// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The numbers umbra shows on stderr, in its progress lines and its
// summaries (docs/adr/0023-phases-are-timed-and-reported.md). ADR 0023
// keeps the rates of docs/adr/0002-cli-diagnostics-on-stderr.md:
//
//   845 ms   2.31 s   1 min 12 s   2 h 5 min    durations
//   3.1 Gsamples/s   850.0 rays/s               rates, SI prefixes
//   9,876   2,073,600   18.4M   1.2G            counts, shortened from 10M
//
// A size in bytes writes itself, with a binary prefix: "6.21 GiB"
// (include/umbra/base/quantity/quantity_format.h).
//
// The units of time let a reader take in a phase of any length, from
// milliseconds to hours, at a glance. The two decimals of seconds show the
// changes measured between runs. A count stays exact up to the sizes a
// user checks it against, such as the pixels of an image or the prims of a
// stage. Every number uses a decimal point and a comma between thousands,
// whatever the locale.

#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic {

// Writes a duration:
//
// - below a second, whole milliseconds ("845 ms");
// - below a minute, seconds with two decimals ("2.31 s");
// - below an hour, minutes and whole seconds ("1 min 12 s");
// - from an hour, hours and whole minutes ("2 h 5 min").
//
// A negative duration is shown as zero. From a minute on, the text is
// quantity::FormatMinutesAndHours's
// (include/umbra/base/quantity/quantity_format.h), as for every quantity
// of time.
[[nodiscard]] std::string FormatDuration(std::chrono::duration<double> time);

// Writes a rate of `unit` per second, with an SI prefix and one decimal
// ("3.1 Gsamples/s", "850.0 samples/s"). A negative rate is shown as zero.
[[nodiscard]] std::string FormatRate(double per_second, std::string_view unit);

// Writes a count. Below 10 million, it is in full, with a comma between
// thousands ("2,073,600"). From 10 million, it is in millions with one
// decimal ("18.4M"). From the count that rounds to 1000.0M, it is in
// billions ("1.2G").
[[nodiscard]] std::string FormatCount(std::uint64_t count);

// Writes `count` as the count above, whatever it counts.
template <quantity::Numbered Tag>
[[nodiscard]] std::string FormatCount(quantity::Count<Tag> count) {
  return FormatCount(std::uint64_t{count.Value()});
}

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
