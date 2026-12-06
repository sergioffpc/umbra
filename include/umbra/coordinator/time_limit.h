// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A run's time limit: the budget of time a render is given, a farm's slot
// that ends or a machine free overnight
// (docs/adr/0042-a-time-limit-suspends-the-run.md).
//
// The budget is the run's, measured on the coordinator's clock from the
// start of the run, not from the start of each frame. When it runs out, the
// run suspends as on SIGTSTP: the coordinator hands out no more passes,
// folds what its render nodes rendered, writes the checkpoint and the
// frames done, and ends with a suspended run's exit status. Running the
// same command again resumes, with a budget of its own, so that a frame
// may render over several budgets.
//
// `umbra render --time-limit=<duration>` gives it, in whole hours, minutes
// and seconds, from the largest unit down: "90s", "45m", "8h", "1h30m".

#ifndef UMBRA_COORDINATOR_TIME_LIMIT_H_
#define UMBRA_COORDINATOR_TIME_LIMIT_H_

#include <chrono>
#include <expected>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The time limit `text` gives: one or more whole numbers each followed by
// its unit, `h`, `m` or `s`, each unit at most once and from hours down to
// seconds, summed. Fails with kInvalidArgument, naming --time-limit, for
// anything else, and for a limit of zero, which would suspend a run before
// it rendered.
[[nodiscard]] std::expected<std::chrono::seconds, core::Error> ParseTimeLimit(
    std::string_view text);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_TIME_LIMIT_H_
