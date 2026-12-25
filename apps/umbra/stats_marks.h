// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Which figures of `umbra stats` are marked: the ones that say where to look.
//
// The problem. The text of one frame has about forty lines. Most of its figures
// are as they should be. A few may say that something waited or went wrong, and
// the reader has to find those.
//
// The solution. On a terminal, such a figure is drawn in reverse video, as the
// live progress draws its own (apps/umbra/figure_marks.h, which owns the mark).
// Here [...] stands for it:
//
//   Device gpu0 (gpu): fits
//     passes: 256 passes in 126 batches, each 67 ms
//     waiting: [3.00 s (25%)]
//
// A figure is marked for one of three reasons:
//
// 1. It is a wait, and a large part of its phase. The wait takes at least 25%
//    of the phase's time, and the phase takes at least a second. WaitingOf
//    decides this.
//
//      the wait                                       its phase
//      a device's `waiting`                           the frame's render
//      the time a load or a write blocked on IO       that load or write
//      a render node's memory stalled and throttled   its time on the frame
//
//    The report does not change once it is written. So one limit is enough,
//    without the second, lower limit by which the live progress keeps a mark
//    from blinking.
// 2. It says that something went wrong, whatever its size: a lost render node,
//    a device that the frame did not fit, or passes that were returned.
// 3. A hint names it, whatever its share. A hint is umbra's advice on what held
//    the render back (include/umbra/contract/metric/hints.h). HintOn finds the
//    hint, and this table gives the figure of each rule:
//
//      load-io, write-io   the time that the load or the write was blocked
//      memory-limit        how often the memory limit was reached
//      memory-stall        the time that the render node's memory stalled
//      cpu-limit           the time that the render node was throttled
//      device-share        the device's passes
//      network-buffer      the render node's film wait
//      film-interval       the cost of each of the render node's films
//
//    The text does not show the figures of the other rules, so those mark
//    nothing. Nor does it show the coordinator node's own machine, which some
//    hints are about.
//
// Figures that are high and normal have no mark: the shares of the render, the
// denoise and the write, the memory in use, and the throughputs.

#pragma once

#include <optional>
#include <string_view>

#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// What a hint is about. An empty render node or device matches
// any.
struct HintSubject {
  // The rule's name, such as "load-io".
  std::string_view rule;
  // The host of the render node that the hint names.
  std::string_view render_node;
  // The device that the hint names.
  std::string_view device;
};

// kMarked when either of `one` and `other` is.
[[nodiscard]] Attention Either(Attention one, Attention other);

// Whether a wait of `waited` deserves attention, in a phase that took `phase`.
// It does from 25% of the phase on, when the phase took a second or more. It
// does not when either time is missing.
[[nodiscard]] Attention WaitingOf(std::optional<Seconds> waited,
                                  std::optional<Seconds> phase);

// kMarked when a hint of the frame that `report` reports is about `subject`.
// Render nodes on one host share its name, so a hint about one matches all of
// them.
[[nodiscard]] Attention HintOn(const base::bridge::json::Value& report,
                               const HintSubject& subject);

// kMarked when a write-io hint of the frame that `report` reports is about the
// product whose file is `file`. The hint has no member for the product, so this
// looks for the file at the start of the hint's finding.
[[nodiscard]] Attention WriteHintOn(const base::bridge::json::Value& report,
                                    std::string_view file);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
