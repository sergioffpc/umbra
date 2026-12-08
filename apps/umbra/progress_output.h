// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra shows the progress of its work on stderr
// (docs/adr/0002-cli-diagnostics-on-stderr.md): the sink of core's phases
// (include/umbra/core/progress.h), which draws one line per phase,
//
//   Loading stage: 100% (3/3 layers), 412 ms, 1,204 prims, done.
//   Syncing scene:  42% (2,100,000/5,000,000 prims) | 1.2 Mprims/s, ETA 2.40 s
//   Rendering a.exr:  12% (8/64 passes) | Ctrl-C again within 3 s to cancel
//
// A phase's line shows its name, the work done and, once it knows it, the
// total, in its unit. A timer thread per phase shown reads the phase's
// counters and draws the line. On a terminal the line is redrawn in place,
// at most every 100 ms, with the phase's rate and time left when it
// measures them; otherwise a line is written at every 10%. A phase ends
// with its "done." line, which adds the time core measured and the sizes
// it was given, or its "failed." line. One phase shows its line at a time:
// core begins a phase that runs beside it only once its line may show.
//
// A notice of core's (core::SetProgressNotice), such as the countdown of a
// cancel, ends the line drawn in place after " | ", whichever phase draws
// it, so that log lines cannot scroll it away; off a terminal, or with
// progress hidden, it is one info line of the cluster's, once per notice
// set.

#ifndef UMBRA_APPS_UMBRA_PROGRESS_OUTPUT_H_
#define UMBRA_APPS_UMBRA_PROGRESS_OUTPUT_H_

#include <cstdint>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// Whether progress is shown: -q hides it.
enum class ProgressDisplay : std::uint8_t {
  // No progress line and no timer thread per phase: core's phases are only
  // timed. A notice is still its info line, which -q hides unless UMBRA_LOG
  // enables the cluster's.
  kHidden,
  // Shown in place on a terminal, at every 10% otherwise.
  kShown,
};

// Shows the progress of core's phases from now on as `display` asks, in
// place when stderr is a terminal and at every 10% otherwise, by
// installing the sink. Call it at startup, before a phase begins; until
// then nothing is shown, not even a notice.
void ConfigureProgress(ProgressDisplay display);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_PROGRESS_OUTPUT_H_
