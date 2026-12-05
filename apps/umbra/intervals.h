// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interval `umbra render` takes: how often its coordinator writes the
// run's checkpoint (--checkpoint-interval, include/umbra/resume/
// checkpoint_file.h).
//
// A checkpoint is written every 10 minutes by default: a crash loses at
// most that much of the render.

#ifndef UMBRA_APPS_UMBRA_INTERVALS_H_
#define UMBRA_APPS_UMBRA_INTERVALS_H_

#include <chrono>
#include <expected>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// How often a run writes its checkpoint by default.
inline constexpr std::chrono::seconds kDefaultCheckpointInterval{600};

// The interval of `text`, --checkpoint-interval's value: a whole number
// above 0 followed by its unit, "s", "m" or "h" ("90s", "10m", "2h"), or
// alone for seconds, at most a year. Fails with kInvalidArgument, naming
// the option, for anything else.
[[nodiscard]] std::expected<std::chrono::seconds, core::Error> ParseInterval(
    std::string_view text);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_INTERVALS_H_
