// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The mark of the figures of waiting. What it marks, and when, is in
// apps/umbra/figure_marks.h.
//
// FigureMarks keeps two sets of keys: the figures marked at the redraw
// before, and those marked at this one. A figure is marked at this redraw
// when its share reaches the upper share, or when it was marked before and
// its share is not below the lower one. A new redraw makes this redraw's
// set the one before, so a figure not drawn loses its mark.

#include "figure_marks.h"

#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/quantity/fraction.h"

namespace umbra::diagnostics {
namespace {

// Swaps the foreground and the background: SGR 7, ESC [ 7 m.
constexpr std::string_view kReverse = "\x1b[7m";
// Swaps them back, and leaves every other style as it is: SGR 27,
// ESC [ 27 m.
constexpr std::string_view kNotReverse = "\x1b[27m";

}  // namespace

std::string Marked(std::string_view text) {
  return std::format("{}{}{}", kReverse, text, kNotReverse);
}

void FigureMarks::BeginRedraw() { before_ = std::exchange(now_, {}); }

std::string FigureMarks::MarkWaiting(std::string_view key,
                                     base::quantity::Fraction share,
                                     std::string_view text) {
  const bool was_marked = before_.contains(key);
  if (share >= kMarkedFrom || (was_marked && share >= kUnmarkedBelow)) {
    now_.emplace(key);
    return Marked(text);
  }
  return std::string(text);
}

}  // namespace umbra::diagnostics
