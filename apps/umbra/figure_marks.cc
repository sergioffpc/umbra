// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the figures of waiting get their marks. Which are marked, and when, is in
// apps/umbra/figure_marks.h.
//
// FigureMarks keeps two sets of keys: the figures marked at the redraw before,
// and those marked at this one.
//
// 1. BeginRedraw makes this redraw's set the one before, and starts an empty
//    one.
// 2. MarkWaiting marks a figure when its share is 25% or more. It also marks it
//    when the share is 15% or more and the key is in the set of the redraw
//    before. A marked figure's key goes into this redraw's set.
//
// So a figure that a redraw leaves out is not in its set, and has lost its
// mark.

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
