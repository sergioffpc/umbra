// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra shows the progress of its work on stderr
// (docs/adr/0002-cli-diagnostics-on-stderr.md). This file holds the sink of
// diagnostic's phases (include/umbra/base/diagnostic/progress.h). The sink
// draws one line per phase:
//
//   Loading stage: 100% (3/3 layers), 412 ms, 1,204 prims, done.
//   Syncing scene:  42% (2,100,000/5,000,000 prims) | 1.2 Mprims/s, ETA 2.40 s
//   Rendering a.exr:  12% (8/64 passes) | Ctrl-C again within 3 s to cancel
//
// A phase's line shows its name and the work done, in the phase's unit. It
// shows the total too, once the phase knows it. Each phase shown has a timer
// thread that reads the phase's counters and draws the line:
// - On a terminal, the line is redrawn in place, at most every 100 ms. It
//   adds the phase's rate and time left when the phase measures them.
// - Elsewhere, a new line is written at every 10%.
// A phase ends with its "done." line or its "failed." line. The "done."
// line adds the time that core measured and the sizes the phase was given.
// One phase shows its line at a time. Core begins a phase that runs beside
// it only once its line may show.
//
// On a terminal, the machine's lines follow the phase's line, when the app
// gives a reader of the machine's counters (apps/umbra/machine_lines.h):
//
//   Rendering a.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
//     disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s, 60% blocked
//
// They are redrawn with the phase's line, and erased when the phase writes
// its last line. A figure that holds the phase back is drawn in reverse
// video (apps/umbra/figure_marks.h). Off a terminal, and with progress
// hidden, they never show.
//
// A notice is a message of diagnostic's (base::diagnostic::SetProgressNotice),
// such as the countdown of a cancel. On a terminal, it ends the line drawn in
// place, after " | ", whichever phase draws the line. Log lines then cannot
// scroll it away. Off a terminal, or with progress hidden, a notice is one info
// line of the cluster component, once each time a notice is set.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/machine_sample.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// Whether progress is shown. The -q option hides it.
enum class ProgressDisplay : std::uint8_t {
  // No progress line and no timer thread per phase. Core still times its
  // phases. A notice is still an info line, which -q hides unless UMBRA_LOG
  // enables the cluster component.
  kHidden,
  // Shown in place on a terminal, and at every 10% elsewhere.
  kShown,
};

// Reads the machine's counters now, for the lines under a phase's line.
// The timer thread of the phase shown calls it every 100 ms.
using MachineReader = base::machine::MachineSample (*)();

// Installs the sink that shows the progress of diagnostic's phases, as
// `display` asks. The line is drawn in place when stderr is a terminal, and at
// every 10% elsewhere. On a terminal, `machine` gives the counters of the lines
// under the phase's line. Without it, no such line shows. Call it at
// startup, before a phase begins. Until then nothing is shown, not even a
// notice.
void ConfigureProgress(ProgressDisplay display,
                       MachineReader UMBRA_NULLABLE machine = nullptr);

// Whether the progress is drawn in place, as ConfigureProgress found: it is
// shown, and stderr is a terminal. The process then keeps its lines on the
// terminal's last lines, and no other process may write there
// (stderr_output.h).
[[nodiscard]] bool IsProgressDrawnInPlace();

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
