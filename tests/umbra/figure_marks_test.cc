// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks when a figure of waiting on the machine's lines is marked
// (apps/umbra/figure_marks.h). A figure is marked, in reverse video, when its
// share of the time is high. The mark must neither miss a high share nor blink.
// So the tests redraw a figure with shares made up for the test, and check
// that:
// - a figure gets its mark once its share reaches 25%, and loses it below 15%;
// - between the two, it stays as it was at the redraw before;
// - each figure keeps its own mark, by its key;
// - a figure that a redraw leaves out loses its mark;
// - a figure without a share is marked whenever it shows.

#include "figure_marks.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "umbra/base/quantity/fraction.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::quantity::FromHundredths;
using ::umbra::diagnostics::FigureMarks;
using ::umbra::diagnostics::Marked;

// The text of the figure "cpu throttled" at a share of `percent` percent,
// at a new redraw of `marks`.
std::string Redrawn(FigureMarks& marks, std::uint64_t percent) {
  marks.BeginRedraw();
  return marks.MarkWaiting("cpu throttled", FromHundredths(percent),
                           "N% throttled");
}

// A figure without a mark gets one at 25%, and not below. The first share is
// 24%, and the next 25%.
TEST(FigureMarks, MarksAFigureOnceItReachesTheUpperShare) {
  FigureMarks marks;

  EXPECT_EQ(Redrawn(marks, 24), "N% throttled");
  EXPECT_EQ(Redrawn(marks, 25), "\x1b[7mN% throttled\x1b[27m");
}

// Between 15% and 25%, a figure stays as it was. A share of 20% has no mark at
// first. After a share of 30% the mark stays at 15%, goes at 14%, and does not
// come back at 20%.
TEST(FigureMarks, KeepsTheMarkBetweenTheTwoShares) {
  FigureMarks marks;

  EXPECT_EQ(Redrawn(marks, 20), "N% throttled");
  EXPECT_EQ(Redrawn(marks, 30), Marked("N% throttled"));
  EXPECT_EQ(Redrawn(marks, 15), Marked("N% throttled"));
  EXPECT_EQ(Redrawn(marks, 14), "N% throttled");
  EXPECT_EQ(Redrawn(marks, 20), "N% throttled");
}

// Each figure has a mark of its own. Two are marked at once, and at the next
// redraw one falls to 10% and loses its mark. The other falls to 20% and keeps
// it.
TEST(FigureMarks, MarksEachFigureByItsKey) {
  FigureMarks marks;
  marks.BeginRedraw();
  static_cast<void>(
      marks.MarkWaiting("cpu pressure", FromHundredths(40), "40% pressure"));
  static_cast<void>(
      marks.MarkWaiting("disk blocked", FromHundredths(30), "30% blocked"));

  marks.BeginRedraw();
  EXPECT_EQ(
      marks.MarkWaiting("cpu pressure", FromHundredths(10), "10% pressure"),
      "10% pressure");
  EXPECT_EQ(
      marks.MarkWaiting("disk blocked", FromHundredths(20), "20% blocked"),
      Marked("20% blocked"));
}

// A figure left out at a redraw, as when its source goes, starts unmarked
// when it shows again.
TEST(FigureMarks, ForgetsAFigureNotDrawn) {
  FigureMarks marks;
  EXPECT_EQ(Redrawn(marks, 50), Marked("N% throttled"));
  marks.BeginRedraw();

  EXPECT_EQ(Redrawn(marks, 20), "N% throttled");
}

// A figure without a share, such as the reason a device is slowed down, has no
// limit to reach. Its text is always between the two escape sequences.
TEST(FigureMarks, MarksAFigureWithoutAShareWheneverItShows) {
  EXPECT_EQ(Marked("throttled: thermal"), "\x1b[7mthrottled: thermal\x1b[27m");
}

}  // namespace
}  // namespace umbra::umbra
