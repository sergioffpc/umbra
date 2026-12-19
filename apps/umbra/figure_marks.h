// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The mark of the figures of waiting on the machine's lines
// (docs/adr/0074-the-progress-shows-the-machines-io.md). A figure that
// says a resource holds the render back is drawn in reverse video, so the
// eye finds the bottleneck without reading every line:
//
//   cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
//
// Here [...] stands for the reverse video. Reverse video swaps the
// terminal's own foreground and background, through SGR 7 and SGR 27. It
// reads on any theme, and needs no color.
//
// Only the figures of waiting are marked: the shares blocked, throttled,
// under pressure, stalled or waiting, and a device's slowdown. A high
// share of the CPU's use, a throughput or the memory used is normal, and
// is never marked.
//
// A share is marked with hysteresis, so that its mark does not flicker at
// each redraw. It is marked once it reaches 25% of the last second, and
// unmarked once it falls below 15%. Between the two, it keeps the mark it
// had at the redraw before. Each figure has its own mark, so two
// bottlenecks show at once. A figure without a share, such as
// "throttled: thermal", is marked whenever it shows.
//
// A line opts its figures of waiting in. It draws each share through
// FigureMarks::MarkWaiting, under a key that names the figure on every
// line. It draws each figure without a share through Marked.

#pragma once

#include <functional>
#include <set>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// The share at which a figure of waiting is marked: 25%.
inline constexpr base::quantity::Fraction kMarkedFrom =
    base::quantity::FromHundredths(25);
// The share below which a marked figure loses its mark: 15%.
inline constexpr base::quantity::Fraction kUnmarkedBelow =
    base::quantity::FromHundredths(15);

// `text` in reverse video, with the terminal's foreground and background
// swapped.
[[nodiscard]] std::string Marked(std::string_view text);

// The marks of a phase's figures of waiting, from one redraw to the next.
class FigureMarks {
 public:
  // Starts a redraw. The figures marked at the redraw before keep their
  // marks for it. A figure not drawn since then forgets its mark.
  void BeginRedraw();

  // `text`, the figure of waiting named `key`, marked when its share holds
  // the render back. `share` is the share of the last second it shows.
  // `key` names the figure alone among the figures of every line,
  // such as "disk blocked".
  [[nodiscard]] std::string MarkWaiting(std::string_view key,
                                        base::quantity::Fraction share,
                                        std::string_view text);

 private:
  // The keys of the figures marked at the redraw before.
  std::set<std::string, std::less<>> before_;
  // The keys of the figures marked at this redraw.
  std::set<std::string, std::less<>> now_;
};

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
