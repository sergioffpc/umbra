// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the times of a run's frames spread, in four numbers and one line of
// blocks (docs/adr/0080-umbra-stats-draws-a-runs-frames.md). This file owns the
// median, the percentile and the sparkline that `umbra stats` shows.
//
// The problem. A run has 1000 frames, and so 1000 times. Nobody reads them all.
// Their mean alone misleads: nine frames of 10 s and one of 110 s have a mean
// of 20 s, and no frame took that long. The user asks two things. How long does
// a frame take, usually and at worst? And where in the shot are the slow ones?
//
// The four numbers answer the first question. Take eight frames, and sort their
// times:
//
//   frame         1    2    3    4    5    6    7    8
//   time, in s   10   10   11   10   16   10   11   13
//
//   sorted       10   10   10   10   11   11   13   16
//                │              └─┬──┘              │
//                least          median           most, and the
//                                10.5            95th percentile
//
// - The least and the most are the first and the last.
// - The median is the middle. Half the frames take less, and half take more.
//   One very slow frame hardly moves it, unlike the mean. With an even number
//   of frames, two are in the middle, and the median is halfway between them.
// - The 95th percentile is the time that 95 of 100 frames do not exceed. It
//   says how long the slow frames take, without the few slowest, which may be
//   accidents. umbra takes it by the nearest rank: 95% of the number of frames,
//   rounded up, is a place in the sorted list. Of 20 frames it is the 19th,
//   since 95% of 20 is 19. Of the 8 above it is the last, since 7.6 rounds up
//   to 8.
//
// The sparkline answers the second question. It is a row of blocks, one per
// frame, in the order of the frames. The higher the block, the longer the
// frame. The eight frames above give the second line here, and frame 5 stands
// out:
//
//   frame time: median 10.50 s, 95th percentile 16.00 s, 10.00 s to 16.00 s
//     ▁▁▂▁█▁▂▅
//
// Reading it. There are eight heights. The lowest stands for the least time
// drawn, and the highest for the most. So even a small difference fills the
// whole height, and may look large. The line above it says how large it is.
// Only times that are all equal stay flat, at the lowest height.
//
// Many frames. A sparkline has 64 blocks at most. In a longer run, each block
// stands for several frames that follow each other, and draws the longest of
// them. A mean would hide one slow frame among quick ones.

#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "stats_fields.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The most columns a sparkline takes. A run of more frames shares each
// column among consecutive frames.
inline constexpr std::size_t kSparklineColumns = 64;

// How a time spreads over frames.
struct Spread {
  // The middle time, or the mean of the two middle times.
  Seconds median{};
  // The time that 95% of the frames do not exceed, by the nearest rank.
  Seconds percentile_95{};
  // The least time of a frame.
  Seconds least{};
  // The most time of a frame.
  Seconds most{};
};

// The spread of `times`, one per frame. `times` holds one time at least.
[[nodiscard]] Spread SpreadOf(std::span<const Seconds> times);

// The sparkline of `times`, one per frame, in their order. Each column is one
// of the blocks from ▁, for the column of the least time, to █, for that of the
// most. A column shared by several frames draws the most time among them. Times
// that are all equal draw ▁. `times` holds one time at least.
[[nodiscard]] std::string Sparkline(std::span<const Seconds> times);

// Adds a line `label` of how `times`, one per frame, spread, then their
// sparkline under it. `times` holds one time at least.
void AddSpread(Lines& lines, std::string_view label,
               std::span<const Seconds> times);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
