// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the spread of a run's times, and its sparkline, are computed. What they
// are is in apps/umbra/stats_spread.h.
//
// The spread sorts a copy of the times, and reads the median, the 95th
// percentile, the least and the most from their places in it.
//
// The sparkline takes two steps:
// 1. Share the frames out among the columns, in order. Of n frames and c
//    columns, frame i goes to column i × c / n, rounded down. Each column keeps
//    the most time of its frames. There are as many columns as frames, up to
//    kSparklineColumns.
// 2. Give each column a block. The range from the least column to the most is
//    cut into eight equal parts, one per block, from the lowest. A column takes
//    the block of the part that it falls in. The most itself lies at the end of
//    the last part, and takes the highest block.
//
// With columns from 10 s to 16 s, each part is 0.75 s wide. A column of 11 s
// falls in the second part, from 10.75 s to 11.5 s, and draws ▂.

#include "stats_spread.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "stats_fields.h"
#include "umbra/base/quantity/fraction.h"

namespace umbra::stats {
namespace {

// How far along the sorted times the 95th percentile is.
constexpr base::quantity::Fraction kPercentileShare(0.95F);

// The blocks of a sparkline, from the lowest to the highest.
constexpr std::array<std::string_view, 8> kBlocks = {
    "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█",
};

// The time of each column: the most time of the frames the column draws.
std::vector<Seconds> Columns(std::span<const Seconds> times) {
  const std::size_t columns = std::min(times.size(), kSparklineColumns);
  std::vector<Seconds> folded(columns, Seconds::min());
  for (const auto& [frame, time] : std::views::enumerate(times)) {
    Seconds& column =
        folded.at(static_cast<std::size_t>(frame) * columns / times.size());
    column = std::max(column, time);
  }
  return folded;
}

// The block that draws `time`, where `least` draws the lowest block and `most`
// the highest. It is the lowest when the two are the same.
std::string_view BlockOf(Seconds time, Seconds least, Seconds most) {
  if (most <= least) {
    return kBlocks.front();
  }
  const double share = (time - least) / (most - least);
  const auto block =
      static_cast<std::size_t>(share * static_cast<double>(kBlocks.size()));
  return kBlocks.at(std::min(block, kBlocks.size() - 1));
}

}  // namespace

Spread SpreadOf(std::span<const Seconds> times) {
  std::vector<Seconds> sorted(times.begin(), times.end());
  std::ranges::sort(sorted);
  const std::size_t middle = sorted.size() / 2;
  const Seconds median = sorted.size() % 2 == 0
                             ? (sorted.at(middle - 1) + sorted.at(middle)) / 2.0
                             : sorted.at(middle);
  const auto rank = static_cast<std::size_t>(std::ceil(
      double{kPercentileShare.Value()} * static_cast<double>(sorted.size())));
  return Spread{
      .median = median,
      .percentile_95 = sorted.at(std::max<std::size_t>(rank, 1) - 1),
      .least = sorted.front(),
      .most = sorted.back(),
  };
}

std::string Sparkline(std::span<const Seconds> times) {
  const std::vector<Seconds> columns = Columns(times);
  const auto [least, most] = std::ranges::minmax(columns);
  std::string line;
  for (const Seconds column : columns) {
    line += BlockOf(column, least, most);
  }
  return line;
}

void AddSpread(Lines& lines, std::string_view label,
               std::span<const Seconds> times) {
  const Spread spread = SpreadOf(times);
  lines.Add(1, label,
            std::format("median {}, 95th percentile {}, {} to {}",
                        Duration(spread.median), Duration(spread.percentile_95),
                        Duration(spread.least), Duration(spread.most)));
  lines.Add(2, Sparkline(times));
}

}  // namespace umbra::stats
