// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how a progress line is cut to the terminal's width
// (apps/umbra/stderr_output.h). A line that is too long would wrap onto a
// second one, and the next redraw would leave a piece of it behind. The tests
// give the width themselves, and check that:
// - each character takes one column, and a cut never splits the bytes of one;
// - the suffix shows whole when the terminal is wider than it;
// - an escape sequence, such as a figure's reverse video, takes no column
//   and is never split;
// - a cut line that holds a style ends with its reset, so the style never
//   runs into the clear after the line.

#include "stderr_output.h"

#include <gtest/gtest.h>

#include <string>

namespace umbra::umbra {
namespace {

using ::umbra::diagnostics::FitColumns;

// A line of 16 characters stays whole in 20 columns.
TEST(FitColumns, KeepsALineThatFits) {
  EXPECT_EQ(FitColumns("disk ↓150.0 MB/s", "", 20), "disk ↓150.0 MB/s");
}

// The arrow is one character of three bytes. Six columns hold "disk " and all
// three bytes of it.
TEST(FitColumns, CutsBetweenCodePoints) {
  EXPECT_EQ(FitColumns("disk ↓150.0 MB/s", "", 6), "disk ↓");
}

// The line gives way, and not the suffix. " | cancel" takes 9 of the 15
// columns, so 6 are left for the line.
TEST(FitColumns, CutsTheLineBeforeTheSuffix) {
  EXPECT_EQ(FitColumns("Rendering a.exr: 42%", "cancel", 15),
            "Render | cancel");
}

// An escape sequence shows nothing. The line shows 26 characters, and fits in
// 29 columns, though its escape sequences make it 35 characters long.
TEST(FitColumns, GivesTheEscapeSequencesNoColumn) {
  const std::string line = "cpu \x1b[7m31% pressure\x1b[27m · ram 68%";

  EXPECT_EQ(FitColumns(line, "", 29), line);
}

// A cut within a marked figure keeps whole escape sequences only, and
// resets the style after the cut.
TEST(FitColumns, ResetsTheStyleOfALineCutWithinIt) {
  EXPECT_EQ(FitColumns("cpu \x1b[7m31% pressure\x1b[27m", "", 7),
            "cpu \x1b[7m31%\x1b[0m");
}

}  // namespace
}  // namespace umbra::umbra
