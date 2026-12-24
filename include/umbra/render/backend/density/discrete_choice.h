// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A random choice among a finite set, where a heavier element is chosen more
// often. umbra chooses a light this way, with the light's power as its weight.
// This file owns what the probability of a choice is, and inversion, the method
// that makes the choice from one random number.
//
// The problem. A scene may hold thousands of lights, and a sample asks only one
// of them for light. A strong light matters more than a weak one, so it should
// be asked more often. But the sampler only gives uniform numbers: numbers
// spread evenly from 0 to 1, where every part of the range is as likely as any
// other (include/umbra/render/backend/sampler/sampler.h). So a uniform number
// has to become a choice that favors some elements.
//
// Probability. The probability of a choice is the share of the draws in which
// it comes out, over many draws. It is a number from 0, never, to 1, always,
// and has no unit. The probabilities of all the elements add up to 1, since
// each draw chooses one. Here an element's probability is its share of the
// total weight: with the weights 1, 2 and 1, the probabilities are 0.25, 0.5
// and 0.25.
//
// Inversion. Lay the elements end to end from 0 to 1, each in a cell as wide as
// its probability. Then see in which cell the uniform number falls:
//
//   element      0           1           2
//            ├───────┼───────────────┼───────┤
//            0      0.25        ▲   0.75     1
//                              0.6
//
// The number 0.6 falls in the cell of element 1, and chooses it. A uniform
// number falls in a cell as often as the cell is wide, so each element comes
// out with its probability.
//
// The table. The ends of the cells are running sums of the probabilities: 0,
// 0.25, 0.75 and 1. CumulativeOf makes that table on the host, as a device
// commits. The weights w₀ … wₙ₋₁ are never negative, and
//
//   pᵢ = wᵢ / Σⱼ wⱼ       c₀ = 0,  cᵢ₊₁ = cᵢ + pᵢ,  up to cₙ = 1
//
// Cell i is [cᵢ, cᵢ₊₁): it holds its left end, and not its right one.
//
// Finding the cell. Choose looks for the cell by bisection. It compares the
// number with the sum in the middle of the table, and keeps the half where the
// number lies. It halves again until one cell is left. For n elements, that
// takes ⌈log₂ n⌉ steps: 10 for 1024 lights.
//
// Why not an alias table. An alias table is another way to make the choice, and
// finds the element in one step however many there are. But it gives an element
// several separate parts of the range from 0 to 1. Two close numbers may then
// choose elements that lie far apart. Inversion keeps the order of the numbers,
// and so it keeps them well spread. For example, the numbers 0.1, 0.3, 0.6 and
// 0.9 choose the elements 0, 1, 1 and 2, exactly in the proportions 1 : 2 : 1.
//
// Rounding. The table holds floats, so the width of a cell differs a little
// from wᵢ / Σⱼ wⱼ. The choice is really made with the width. So the probability
// returned is that width, cᵢ₊₁ − cᵢ as floats. The widths add up to exactly 1.
// An element of weight 0 has an empty cell, and is never chosen. An element
// with less than about 2⁻²⁴ of the total weight may have an empty cell too,
// since a float cannot tell the two ends of the cell apart. What that element
// would add to the image is lost.
//
// Choosing is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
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
