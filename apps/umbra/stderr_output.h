// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The writer on stderr that umbra's log and progress outputs share
// (log_output.h, progress_output.h). On a terminal, the progress line of
// the current phase stays on the last line. A diagnostic clears the
// progress line, writes its own lines, and draws the progress line again
// below them. All of that is one write, so the two never interleave. A
// suffix may end the progress line, whichever phase draws it. Lines may
// follow the progress line, such as the machine's IO line: they are drawn,
// cleared and ended with it.
//
// While a process draws its progress on a terminal, it alone writes there.
// The lines of a process it forks reach the terminal through this writer
// (stderr_relay.h).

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
// so the suffix shows whole when it takes fewer columns. Each UTF-8 code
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
// An empty suffix adds nothing. The line shown is drawn again at once.
void SetProgressSuffix(std::string_view suffix);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
