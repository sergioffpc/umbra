// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node computes a render node's T from its film costs. The
// rule, and why, is in include/umbra/coordinator/run/film_interval.h.
//
// 1. A film's cost goes into its product's smoothed cost. The first film
//    sets the smoothed cost. Each later film moves it by α of the
//    difference.
// 2. C sums the smoothed costs of every product the render node has sent a
//    film of.
// 3. T = N·C/f is kept as the wanted T, then clamped to the bounds. When no
//    render node is counted, N is 1, the render node itself.

#include "umbra/coordinator/run/film_interval.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <ranges>

#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/numbered.h"

namespace umbra::coordinator::run {

FilmInterval FilmIntervalOf(std::chrono::duration<double> cost,
                            base::quantity::RenderNodeCount render_nodes) {
  const base::quantity::RenderNodeCount counted =
      std::max(render_nodes, base::quantity::RenderNodeCount(1));
  const std::chrono::duration<double> wanted =
      cost * static_cast<double>(counted.Value()) / double{kFilmBudget.Value()};
  return {
      .interval =
          std::clamp(wanted, kShortestFilmInterval, kLongestFilmInterval),
      .wanted = wanted,
      .cost = cost,
      .render_nodes = counted,
  };
}

void FilmCosts::Add(base::quantity::ProductIndex product,
                    std::chrono::duration<double> cost) {
  const auto [smoothed, first] = smoothed_.try_emplace(product, cost.count());
  if (!first) {
    smoothed->second =
        base::math::Lerp(smoothed->second, cost.count(), kFilmCostWeight);
  }
}

std::optional<std::chrono::duration<double>> FilmCosts::PerInterval() const {
  if (smoothed_.empty()) {
    return std::nullopt;
  }
  double sum = 0.0;
  for (const double smoothed : std::views::values(smoothed_)) {
    sum += smoothed;
  }
  return std::chrono::duration<double>(sum);
}

}  // namespace umbra::coordinator::run
