// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the stderr writer cuts a progress line to the terminal's
// width (apps/umbra/stderr_output.h). The tests give the width by hand,
// and check that:
// - each code point takes one column, and a cut never splits one;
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

TEST(FitColumns, KeepsALineThatFits) {
  EXPECT_EQ(FitColumns("disk ↓150.0 MB/s", "", 20), "disk ↓150.0 MB/s");
}

TEST(FitColumns, CutsBetweenCodePoints) {
  EXPECT_EQ(FitColumns("disk ↓150.0 MB/s", "", 6), "disk ↓");
}

TEST(FitColumns, CutsTheLineBeforeTheSuffix) {
  EXPECT_EQ(FitColumns("Rendering a.exr: 42%", "cancel", 15),
            "Render | cancel");
}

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
