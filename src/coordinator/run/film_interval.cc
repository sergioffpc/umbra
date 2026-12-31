// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node computes the T of a render node. The rule, and why,
// is in include/umbra/coordinator/run/film_interval.h.
//
// 1. Each film moves the smoothed cost of its product. The first film of a
//    product sets it.
// 2. C is the sum of the smoothed costs.
// 3. T = N·C/f is kept as the T wanted, then brought within the bounds. N is at
//    least 1.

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
