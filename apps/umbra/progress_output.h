// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra shows the progress of its work on stderr
// (docs/adr/0002-cli-diagnostics-on-stderr.md).
//
// A phase is one part of umbra's work, such as loading a scene
// (include/umbra/base/diagnostic/progress.h). Its code only counts the work
// done. It leaves showing the progress to a sink. This file holds the sink of
// the umbra command, which shows one line per phase:
//
//   Loading stage: 100% (3/3 layers), 412 ms, 1,204 prims, done.
//   Syncing scene:  42% (2,100,000/5,000,000 prims) | 1.2 Mprims/s, ETA 2.40 s
//
// A line shows the phase's name and the work done, in the phase's unit. Once
// the phase knows its total, the line shows the total and the percentage too.
// While a phase shows, a thread of the sink, the timer thread, reads the
// phase's counters every 100 ms. What it does with them depends on where stderr
// goes:
//
// - On a terminal, it draws the line again in place, over the old one. The line
//   adds the phase's rate, and the time left at that rate (ETA), when the phase
//   asks for them. A render that goes on from a checkpoint shows the
//   checkpoint's work in the percentage, and leaves it out of the rate.
// - To a file or a pipe, nothing can be drawn over. So it writes a new line at
//   every 10% of the work.
//
// The last line of a phase says how it ended: "done.", "failed.", "suspended."
// or "cancelled.". The "done." line adds the time that the phase measured, and
// the sizes that say how much work it was.
//
// One line at a time. Two phases may run at once, as when the devices start an
// image while the one before still renders. The second phase then begins for
// the sink only once its line may show
// (base::diagnostic::ProgressLine::kLater).
//
// The machine's lines. On a terminal, more lines follow the phase's line. They
// say what the machine is busy with (apps/umbra/machine_lines.h):
//
//   Rendering a.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
//     disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s, 60% blocked
//
// They need a reader of the machine's counters, which the app gives. They are
// drawn again with the phase's line, and erased when the phase ends. A figure
// that holds the phase back is drawn in reverse video
// (apps/umbra/figure_marks.h). Off a terminal, and with progress hidden, they
// never show.
//
// Notices. A notice is a short message that has to stay in view for a while,
// such as "Ctrl-C again within 3 s to cancel"
// (base::diagnostic::SetProgressNotice). A log line would scroll away. So on a
// terminal, the notice ends the line drawn in place, after " | ", whichever
// phase draws the line. While no phase draws one, the notice is that line. Off
// a terminal, or with progress hidden, there is no such line. The notice is
// then one info line of the log's cluster component. It is written when a
// notice is set and none was set before. So a countdown, which changes the
// notice every second, writes one line.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/machine_sample.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// Whether progress is shown. The -q option hides it.
enum class ProgressDisplay : std::uint8_t {
  // No progress line and no timer thread per phase. The phases still measure
  // their time. A notice is still an info line, which -q hides unless
  // UMBRA_LOG enables the cluster component.
  kHidden,
  // Shown in place on a terminal, and at every 10% elsewhere.
  kShown,
};

// Reads the machine's counters now, for the lines under a phase's line.
// The timer thread of the phase shown calls it every 100 ms.
using MachineReader = base::machine::MachineSample (*)();

// Installs the sink that shows the progress of umbra's phases, as `display`
// asks. The line is drawn in place when stderr is a terminal, and written at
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
