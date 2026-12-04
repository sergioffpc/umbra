// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The intervals `umbra render` takes: how often its coordinator writes the
// run's checkpoint (--checkpoint-interval, include/umbra/resume/
// checkpoint_file.h), and T, how often each render node sends a partial
// film of a product frame (--film-interval,
// include/umbra/coordinator/coordinator.h).
//
// A checkpoint is written every 10 minutes by default: a crash loses at
// most that much of the render. T is 1 s for a render node on the
// coordinator's machine, over the loopback, and 30 s for one beyond it:
// a film crosses a network at a cost the loopback does not have, while a
// short T keeps the display and the checkpoint close behind the render.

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

// T for the render nodes of a run, by how each connects to its
// coordinator.
struct FilmIntervals {
  // Over the loopback, from the coordinator's machine.
  std::chrono::duration<double> loopback{1.0};
  // Over a network, from another machine.
  std::chrono::duration<double> network{30.0};
};

// The intervals of `text`, --film-interval's value: "<loopback>,<network>",
// each a number of seconds above 0 ("2,60"), or one number for both
// ("10"), at most a day. Fails with kInvalidArgument, naming the option and
// the order of the two, for anything else.
[[nodiscard]] std::expected<FilmIntervals, core::Error> ParseFilmIntervals(
    std::string_view text);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_INTERVALS_H_
