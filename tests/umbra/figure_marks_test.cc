// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the mark of the figures of waiting on the machine's lines
// (apps/umbra/figure_marks.h). The tests redraw a figure with shares made
// by hand, and check when its text is in reverse video:
// - a figure is marked once it reaches 25%, and unmarked below 15%;
// - between the two, it keeps the mark it had at the redraw before;
// - each figure keeps its own mark, by its key;
// - a figure not drawn at a redraw forgets its mark;
// - a figure without a share is marked whenever it shows.

#include "figure_marks.h"

#include <gtest/gtest.h>

#include <string>

namespace umbra::umbra {
namespace {

using ::umbra::diagnostics::FigureMarks;
using ::umbra::diagnostics::Marked;

// The text of the figure "cpu throttled" at `share` percent, at a new
// redraw of `marks`.
std::string Redrawn(FigureMarks& marks, double share) {
  marks.BeginRedraw();
  return marks.MarkWaiting("cpu throttled", share, "N% throttled");
}

TEST(FigureMarks, MarksAFigureOnceItReachesTheUpperShare) {
  FigureMarks marks;

  EXPECT_EQ(Redrawn(marks, 24.0), "N% throttled");
  EXPECT_EQ(Redrawn(marks, 25.0), "\x1b[7mN% throttled\x1b[27m");
}

// Between 15% and 25%, a figure keeps the mark it had.
TEST(FigureMarks, KeepsTheMarkBetweenTheTwoShares) {
  FigureMarks marks;

  EXPECT_EQ(Redrawn(marks, 20.0), "N% throttled");
  EXPECT_EQ(Redrawn(marks, 30.0), Marked("N% throttled"));
  EXPECT_EQ(Redrawn(marks, 15.0), Marked("N% throttled"));
  EXPECT_EQ(Redrawn(marks, 14.0), "N% throttled");
  EXPECT_EQ(Redrawn(marks, 20.0), "N% throttled");
}

// Two figures over the upper share are both marked, and each falls on its
// own.
TEST(FigureMarks, MarksEachFigureByItsKey) {
  FigureMarks marks;
  marks.BeginRedraw();
  static_cast<void>(marks.MarkWaiting("cpu pressure", 40.0, "40% pressure"));
  static_cast<void>(marks.MarkWaiting("disk blocked", 30.0, "30% blocked"));

  marks.BeginRedraw();
  EXPECT_EQ(marks.MarkWaiting("cpu pressure", 10.0, "10% pressure"),
            "10% pressure");
  EXPECT_EQ(marks.MarkWaiting("disk blocked", 20.0, "20% blocked"),
            Marked("20% blocked"));
}

// A figure left out at a redraw, as when its source goes, starts unmarked
// when it shows again.
TEST(FigureMarks, ForgetsAFigureNotDrawn) {
  FigureMarks marks;
  EXPECT_EQ(Redrawn(marks, 50.0), Marked("N% throttled"));
  marks.BeginRedraw();

  EXPECT_EQ(Redrawn(marks, 20.0), "N% throttled");
}

TEST(FigureMarks, MarksAFigureWithoutAShareWheneverItShows) {
  EXPECT_EQ(Marked("throttled: thermal"), "\x1b[7mthrottled: thermal\x1b[27m");
}

}  // namespace
}  // namespace umbra::umbra
