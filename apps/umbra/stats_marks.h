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
//      the time the checkpoints blocked on IO         writing them
//      a render node's memory stalled and throttled   its time on the frame
//
//    The report does not change once it is written. So one limit is enough,
//    without the second, lower limit by which the live progress keeps a mark
//    from blinking.
// 2. It says that something went wrong, whatever its size: a lost render node,
//    a device that the frame did not fit, a device that heat or a power cap
//    slowed down, or passes that were returned.
// 3. A hint names it, whatever its share. A hint is umbra's advice on what held
//    the render back (include/umbra/contract/metric/hints.h). This table gives
//    the figure of each rule:
//
//      load-io, write-io   the time that the load or the write was blocked
//      checkpoint-io       the time that the checkpoints were blocked
//      device-throttled    the time that the device was slowed down, which
//                          reason 2 marks already
//      memory-limit        how often the memory limit was reached
//      memory-stall        the time that the render node's memory stalled
//      cpu-limit           the time that the render node was throttled
//      device-share        the device's passes
//      network-buffer      the render node's film wait
//      film-interval       the cost of each of the render node's films
//      too-few-passes      the samples per pixel, in a frame of one product
//
//    The text does not show the figures of the other rules, so those mark
//    nothing. Nor does it show the coordinator node's own machine, which some
//    hints are about.
//
// The time blocked on IO is the larger of two measures, as for the hints
// (apps/umbra/stats_io.h).
//
// Which render node a hint is about. A hint names a render node by its host.
// Two render nodes may share a host, and then have devices of the same names.
// The hint also holds the figures that its rule read. So the hint is about the
// one whose own figures equal those. When several do, or none does, nothing is
// marked, since a mark on the wrong render node misleads. The write-io hint
// names no product, so its figures tell the products apart in the same way.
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

// kMarked when either of `one` and `other` is.
[[nodiscard]] Attention Either(Attention one, Attention other);

// Whether a wait of `waited` deserves attention, in a phase that took `phase`.
// It does from 25% of the phase on, when the phase took a second or more. It
// does not when either time is missing.
[[nodiscard]] Attention WaitingOf(std::optional<Seconds> waited,
                                  std::optional<Seconds> phase);

// kMarked when `throttle` says that heat or a power cap slowed a device down,
// for however long.
[[nodiscard]] Attention AttentionOf(const Throttle& throttle);

// kMarked when the frame that `report` reports fired the rule `rule`, whatever
// the hint is about.
[[nodiscard]] Attention HintOn(const base::bridge::json::Value& report,
                               std::string_view rule);

// kMarked when a hint of the rule `rule` is about the render node `node`, one
// of those of `report`.
[[nodiscard]] Attention HintOnNode(const base::bridge::json::Value& report,
                                   const base::bridge::json::Value& node,
                                   std::string_view rule);

// kMarked when a device-share hint is about the device `device` of the render
// node `node`, one of those of `report`.
[[nodiscard]] Attention HintOnDevice(const base::bridge::json::Value& report,
                                     const base::bridge::json::Value& node,
                                     const base::bridge::json::Value& device);

// kMarked when a write-io hint is about `product`, one of those of `report`.
[[nodiscard]] Attention HintOnWrite(const base::bridge::json::Value& report,
                                    const base::bridge::json::Value& product);

// kMarked when a too-few-passes hint is about the samples per pixel of the
// product of `report`. The hint counts the passes of the whole frame. They are
// the samples per pixel of its product when it has one, and of no product when
// it has several.
[[nodiscard]] Attention HintOnSamples(const base::bridge::json::Value& report);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
