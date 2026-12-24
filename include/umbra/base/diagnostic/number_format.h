// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra writes a duration, a rate and a count for a person to read, in its
// progress lines and its messages:
//
//   845 ms   2.31 s   1 min 12 s   2 h 5 min    durations
//   3.1 Gsamples/s   850.0 rays/s               rates, SI prefixes
//   9,876   2,073,600   18.4M   1.2G            counts, shortened from 10M
//
// The rules are those of docs/adr/0023-phases-are-timed-and-reported.md, which
// keeps the rates of docs/adr/0002-cli-diagnostics-on-stderr.md.
//
// Durations. A phase of umbra's work may take milliseconds or hours. "7500 s"
// is hard to picture, and "2 h 5 min" is not. So a duration changes its unit as
// it grows. Seconds have two decimals, which show the changes between one run
// and the next.
//
// Rates. A rate says how much work is done in one second. Rates get large, so a
// letter before the unit, an SI prefix, stands for a power of 1000: k for a
// thousand, M for a million, G for a billion. "3.1 Gsamples/s" is 3.1 billion
// samples per second.
//
// Counts. A user checks a count against a number they know, such as the pixels
// of an image or the prims, the objects, of a scene. So a count is exact below
// 10 million, with a comma between thousands. A larger count is shortened, with
// the letters of the rates: "18.4M" is 18.4 million, and "1.2G" is 1.2 billion.
//
// Every number has a decimal point, whatever the locale. So a message reads the
// same on every machine.
//
// A size in bytes is not written here. It is a quantity, which writes itself:
// "6.21 GiB" (include/umbra/base/quantity/quantity_format.h).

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
// decimal ("18.4M"). From 999.95 million, which would read "1000.0M", it is
// in billions ("1.2G").
[[nodiscard]] std::string FormatCount(std::uint64_t count);

// Writes `count` as the count above, whatever it counts.
template <quantity::Numbered Tag>
[[nodiscard]] std::string FormatCount(quantity::Count<Tag> count) {
  return FormatCount(std::uint64_t{count.Value()});
}

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
