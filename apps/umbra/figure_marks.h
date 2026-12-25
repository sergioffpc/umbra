// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The mark of the figures of waiting on the machine's lines, the lines under
// the live progress (apps/umbra/machine_lines.h,
// docs/adr/0074-the-progress-shows-the-machines-io.md). This file owns the mark
// with hysteresis: when a figure is marked, and when it loses its mark.
//
// The problem. The lines show a dozen figures or more, redrawn ten times per
// second. Most are as they should be. One of them may say that the render
// stands still while it waits for a disk. The user should see that one at a
// glance.
//
// The solution. A figure that says the render is held back is drawn in reverse
// video: the terminal swaps the color of the text with the color behind it.
// This works with any colors that the terminal has. Here [...] stands for it:
//
//   cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
//
// Which figures. Only the figures of waiting can be marked: the shares blocked,
// throttled, under pressure, stalled, waiting, or taken by others, and the
// reason that a device is slowed down. A high share of the CPUs in use, a rate,
// or a nearly full memory is normal, and is never marked.
//
// When. A share is worth a mark from 25%, a quarter of the time or of the
// CPU quota's periods. With that one limit, a share that goes 24%, 26%, 24%,
// 26% would blink at every redraw. So there are two limits. A figure gets its
// mark once its share reaches 25%, and loses it only once the share falls below
// 15%. In between, it stays as it was at the redraw before. This is called
// hysteresis: what happens depends on where the share comes from, and not only
// on where it is.
//
//   share
//   30%           ●
//   25% ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─   gets the mark
//   20%      ●         ●         ●
//   15% ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─   loses the mark
//   10%                     ●
//            no   yes  yes  no   no    marked
//
// The three shares of 20% are the same number. Only the second is marked,
// because the figure had its mark already.
//
// Each figure has a mark of its own, so two things that hold the render back
// show at once. A figure without a share, such as "throttled: thermal", is
// marked whenever it shows.
//
// In the code. FigureMarks::MarkWaiting draws a share, and takes a key, a name
// that tells the figure from all others. Marked draws a figure without a share.
// `umbra stats` draws its marks with Marked too, from the same 25%
// (apps/umbra/stats_marks.h).
//
// Sources:
// - ECMA International, "Control Functions for Coded Character Sets", ECMA-48,
//   5th edition, 1991,
//   https://ecma-international.org/publications-and-standards/standards/ecma-48/;
//   SGR, whose value 7 is the negative image and 27 the positive one.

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
  // Starts a redraw. The marks of the last redraw become those that the figures
  // start from. A figure that the last redraw did not draw has none.
  void BeginRedraw();

  // `text`, the figure of waiting named `key`, marked when its share holds
  // the render back. `share` is the share of the time that the figure shows. No
  // two figures of any line have the same `key`, such as "disk blocked".
  [[nodiscard]] std::string MarkWaiting(std::string_view key,
                                        base::quantity::Fraction share,
                                        std::string_view text);

 private:
  // The keys of the figures that were marked at the redraw before.
  std::set<std::string, std::less<>> before_;
  // The keys of the figures marked at this redraw.
  std::set<std::string, std::less<>> now_;
};

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
