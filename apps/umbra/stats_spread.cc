// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The spread of a time over a run's frames, and its sparkline. See
// apps/umbra/stats_spread.h. The spread sorts a copy of the times. The
// sparkline first folds the times into at most kSparklineColumns columns,
// each the most time of its frames. It then maps each column linearly from
// the least time to the most onto the eight block characters.

#include "stats_spread.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "stats_fields.h"
#include "umbra/base/quantity/fraction.h"

namespace umbra::stats {
namespace {

// The rank of the 95th percentile, as a share of the frames.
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

// The block that draws `time` between `least` and `most`.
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

}  // namespace umbra::stats
