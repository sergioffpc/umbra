// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A choice among a finite set, where a heavier element is drawn more often.
// umbra chooses a light this way, with the light's power as its weight. Host
// code makes the table as a device commits. Drawing from the table is
// single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The idea is to cut the interval from 0 to 1 into one cell per element, each
// as wide as its element is probable. A uniform number then falls in a cell as
// often as the cell is wide. With the weights 1, 2 and 1, the cells are
// [0, 0.25), [0.25, 0.75) and [0.75, 1), and the number 0.6 chooses the
// second element.
//
// The weights w₀ … wₙ₋₁ are never negative. Element i has the probability
// pᵢ = wᵢ / Σⱼ wⱼ. The ends of the cells are the running sums c₀ = 0 and
// cᵢ₊₁ = cᵢ + pᵢ, up to cₙ = 1. Cell i is [cᵢ, cᵢ₊₁). A bisection finds the
// cell of a number in ⌈log₂ n⌉ steps. This is the inversion method, for a
// discrete distribution.
//
// Choose inverts the sums, and uses no alias table. An alias table finds the
// cell in one step, whatever n is. But an alias table shuffles the cells, so
// two close numbers may choose elements far apart. The inversion keeps the
// order of the numbers, and so keeps their stratification
// (include/umbra/render/backend/sampler/sampler.h). A pixel's samples then
// spread over the elements in proportion to their weights.
//
// The probability returned is the width of the cell as the table holds it:
// cᵢ₊₁ − cᵢ in floats. That width differs from wᵢ / Σⱼ wⱼ by rounding. The
// choice is really drawn with the width, and the widths add up to exactly 1.
// An element of weight 0 has an empty cell and is never chosen. An element
// below about 2⁻²⁴ of the total weight may also have an empty cell, because a
// float cannot tell the cell's two ends apart. What that element would add to
// the estimate is lost.
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering:
//   From Theory to Implementation", 4th edition, MIT Press, 2023; section
//   2.3, the inversion method and the discrete case.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/index.h"
#include "umbra/render/backend/density/density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::density {

// An element chosen: its index among the weights, and the probability it was
// chosen with, which is above 0. `Tag` names what the elements are, such as
// a table's emitters (include/umbra/base/quantity/index.h).
template <base::quantity::Numbered Tag>
struct Choice {
  // Its index among the weights.
  base::quantity::Index<Tag> index;
  // The probability it was chosen with.
  Probability probability;
};

// The running sums c₀ … cₙ of the probabilities that `weights` give their n
// elements. There are n + 1 of them, from 0 to 1. There are none when no
// weight is above 0, since there is then nothing to choose. Each weight is
// finite and not negative. Host code.
[[nodiscard]] inline std::vector<float> CumulativeOf(
    std::span<const double> weights) {
  double total = 0.0;
  for (const double weight : weights) {
    UMBRA_EXPECTS(weight >= 0.0, "a weight is never negative, nor NaN");
    total += weight;
  }
  if (!(total > 0.0)) {
    return {};
  }
  std::vector<float> cumulative;
  cumulative.reserve(weights.size() + 1);
  cumulative.push_back(0.0F);
  double sum = 0.0;
  for (const double weight : weights) {
    sum += weight;
    // The last sum is the total, added in the same order, and so exactly 1.
    cumulative.push_back(static_cast<float>(sum / total));
  }
  UMBRA_ENSURES(cumulative.back() == 1.0F,
                "the last sum is the total, over the total");
  return cumulative;
}

// The element that `uniform`, in [0, 1], chooses. `cumulative` holds the
// running sums of CumulativeOf, and is not empty. The caller names what the
// elements are as `Tag`.
template <base::quantity::Numbered Tag>
UMBRA_HOST_DEVICE [[nodiscard]] Choice<Tag> Choose(
    std::span<const float> cumulative, float uniform) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "the sampler's uniforms lie in [0, 1)");
  UMBRA_EXPECTS(cumulative.size() > 1,
                "nothing is chosen where there is nothing to choose");
  const auto sum_at = [&](std::size_t index) UMBRA_NONBLOCKING {
    return cumulative.subspan(index, 1).front();
  };
  // A uniform may round up to 1, which falls in no cell. It then counts as
  // the largest float below 1.
  constexpr float kLargestBelowOne = 0x1.fffffep-1F;
  const float within = uniform < 1.0F ? uniform : kLargestBelowOne;
  // The sum at `low` is always at most the uniform, and the sum at `high`
  // always above it. So the cell they close on is not empty.
  std::size_t low = 0;
  std::size_t high = cumulative.size() - 1;
  while (high - low > 1) {
    const std::size_t middle = low + ((high - low) / 2);
    if (sum_at(middle) <= within) {
      low = middle;
    } else {
      high = middle;
    }
  }
  const Choice<Tag> choice{
      .index = base::quantity::Index<Tag>(static_cast<Tag::Rep>(low)),
      .probability = Probability(sum_at(high) - sum_at(low)),
  };
  UMBRA_ENSURES(choice.probability > Probability(),
                "the uniform lies between the two ends of the cell");
  return choice;
}

// The probability with which Choose chooses the element `index` of the running
// sums `cumulative`: the width of its cell. 0 when there is nothing to choose.
// `index` is below the number of elements.
template <base::quantity::Numbered Tag>
UMBRA_HOST_DEVICE [[nodiscard]] Probability ProbabilityOf(
    std::span<const float> cumulative,
    base::quantity::Index<Tag> index) UMBRA_NONBLOCKING {
  if (cumulative.empty()) {
    return {};
  }
  UMBRA_EXPECTS(index.Position() + 1 < cumulative.size(),
                "an element has a cell between two running sums");
  const std::span<const float> cell = cumulative.subspan(index.Position(), 2);
  return Probability(cell.back() - cell.front());
}

}  // namespace umbra::render::backend::density

UMBRA_ASSUME_NONNULL_END
