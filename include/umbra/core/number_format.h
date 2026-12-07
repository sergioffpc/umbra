// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The numbers umbra shows on stderr, in its progress lines and its
// summaries (docs/adr/0023-phases-are-timed-and-reported.md, which keeps the
// rates and sizes of docs/adr/0002-cli-diagnostics-on-stderr.md):
//
//   845 ms   2.31 s   1 min 12 s   2 h 5 min    durations
//   3.1 Gsamples/s   850.0 rays/s               rates, SI prefixes
//   6.2 GiB   512.0 MiB   900 B                 sizes, binary prefixes
//   9,876   2,073,600   18.4M   1.2G            counts, shortened from 10M
//
// Each unit of time holds a phase from milliseconds to hours at a glance,
// and the two decimals of seconds show the changes measured between runs. A
// count stays exact up to the sizes a user checks it against (the pixels of
// an image, the prims of a stage). They always use a decimal point and a
// comma between thousands, whatever the locale.

#ifndef UMBRA_CORE_NUMBER_FORMAT_H_
#define UMBRA_CORE_NUMBER_FORMAT_H_

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// A duration: whole milliseconds under a second ("845 ms"), seconds with two
// decimals under a minute ("2.31 s"), then minutes and whole seconds
// ("1 min 12 s"), and from an hour hours and whole minutes ("2 h 5 min"). A
// negative duration is shown as zero.
[[nodiscard]] std::string FormatDuration(std::chrono::duration<double> time);

// A rate of `unit` per second, with an SI prefix and one decimal
// ("3.1 Gsamples/s", "850.0 samples/s").
[[nodiscard]] std::string FormatRate(double per_second, std::string_view unit);

// A size in bytes: "900 B" below a KiB, then a binary prefix and one decimal
// ("512.0 MiB", "6.2 GiB").
[[nodiscard]] std::string FormatBytes(std::uint64_t bytes);

// A count: in full with a comma between thousands below 10 million
// ("2,073,600"), then in millions or, from a billion, billions, with one
// decimal ("18.4M", "1.2G").
[[nodiscard]] std::string FormatCount(std::uint64_t count);

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_NUMBER_FORMAT_H_
