// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a time spreads over a run's frames, as `umbra stats` shows it
// (docs/adr/0080-umbra-stats-draws-a-runs-frames.md). A run of many frames
// is read at a glance through its spread: its median, its 95th percentile,
// its least and its most. A sparkline then draws the time frame by frame,
// in one line of block characters, so that a trend or a spike shows:
//
//   frame time: median 1.08 s, 95th percentile 1.15 s, 836 ms to 1.18 s
//     ▄▆▆▆▆▆▆▆▆▆▇██▇▆▇▇▆▆▆▇▇▆▆▆▆▆▆▆▆▆▆▆▆▇▇▇▇▇▇▇▆▆▆▆▆█▁
//
// The sparkline's lowest block is its least column and its highest block
// its most. So it magnifies the differences between frames. The line above
// it gives the range of the times.

#pragma once

#include <cstddef>
#include <span>
#include <string>

#include "stats_fields.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The most columns a sparkline takes. A run of more frames shares each
// column among consecutive frames.
inline constexpr std::size_t kSparklineColumns = 64;

// How a time spreads over frames.
struct Spread {
  // The middle time: half the frames take less, half take more. Between two
  // middle frames, it is their mean.
  Seconds median{};
  // The time that 95% of the frames take at most, by the nearest rank.
  Seconds percentile_95{};
  // The least time of a frame.
  Seconds least{};
  // The most time of a frame.
  Seconds most{};
};

// The spread of `times`, one per frame. `times` holds one time at least.
[[nodiscard]] Spread SpreadOf(std::span<const Seconds> times);

// The sparkline of `times`, one per frame, in their order. Each column is a
// block from ▁ for the least column to █ for the most. A column shared by
// several frames draws the most time among them, so that a spike shows.
// Times all equal draw ▁. `times` holds one time at least.
[[nodiscard]] std::string Sparkline(std::span<const Seconds> times);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
