// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The writer through which umbra's log and its progress reach stderr
// (log_output.h, progress_output.h). It keeps the two apart on a terminal.
//
// The problem. On a terminal, the progress line is drawn again and again in the
// same place, at the bottom. A log line may come at any moment, from any
// thread. If each wrote for itself, the log line would start in the middle of
// the progress line, and the next redraw would write over it.
//
// The solution. Both go through this writer, and it knows which progress line
// shows. To write a log line, it clears the progress line, writes the log line
// in its place, and draws the progress line again below:
//
//   before                               after
//   ┌──────────────────────────────┐     ┌──────────────────────────────┐
//   │ warning: a                   │     │ warning: a                   │
//   │ Rendering a.exr:  42% (108/2 │     │ warning: b                   │
//   │                              │     │ Rendering a.exr:  42% (108/2 │
//   └──────────────────────────────┘     └──────────────────────────────┘
//
// All of that is one write, so nothing else comes in between.
//
// What belongs to the progress line. A suffix may end it, such as the countdown
// of a cancel, whichever phase draws the line. More lines may follow it, such
// as those that show the machine's disk and network. They are drawn, cleared
// and ended with it.
//
// One process. While a process draws its progress on a terminal, it alone
// writes there. The lines of a process that it forks reach the terminal through
// this writer too (stderr_relay.h).

#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// The progress line `line` cut to `columns` columns, ended with " | " and
// `suffix` unless the suffix is empty. The line is cut before the suffix,
// so the suffix shows whole when it takes fewer columns. For example, the line
// "Rendering a.exr: 42%" with the suffix "cancel" in 15 columns gives
// "Render | cancel".
//
// A column is the width of one letter on a terminal. Each UTF-8 code
// point takes one column, and an escape sequence, such as a figure's
// reverse video, none. On a terminal, a wide character (CJK, most emoji)
// takes two columns, and a combining mark none. This count has no wcwidth
// table to know that, so such a line can still wrap. A line cut after a
// style began ends with a reset of every style.
[[nodiscard]] std::string FitColumns(std::string_view line,
                                     std::string_view suffix,
                                     std::size_t columns);

// Writes all of `text` to `output`. Text that cannot be written is dropped,
// because there is nowhere left to report it.
void WriteAll(int output, std::string_view text);

// Writes lines to stderr with one write, above the progress line. When a
// progress line is shown, it clears the line first and draws it again
// after. On a terminal it clears the line even when this process shows
// none. So the lines never follow a line that another process left open on
// the same terminal.
void WriteAboveProgressLine(std::string_view text);

// Has the writer ask again whether stderr is a terminal, at its next
// write. The writer asks once, and keeps the answer. A process that points
// its stderr at another file calls ForgetStderr after it does. An example
// is the child of the fork of `umbra render`, whose stderr becomes a pipe
// (apps/umbra/commands/join.h).
void ForgetStderr();

// Shows `line` as the progress line on the terminal, in place of the one
// shown, and `below` under it, one line each. Each line is cut to the
// terminal's width.
void DrawProgressLine(std::string_view line,
                      std::span<const std::string> below = {});

// Replaces the progress line with `line`, which stays, and ends it. The
// lines drawn below it are erased. The next output starts on a new line.
void EndProgressLine(std::string_view line);

// Ends every progress line drawn from this call on with " | " and `suffix`.
// An empty suffix adds nothing. The line shown is drawn again at once. When no
// line is shown, `suffix` shows as a line of its own, until it is empty or a
// line is drawn.
void SetProgressSuffix(std::string_view suffix);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
