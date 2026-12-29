// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the random choice among a finite set
// (include/umbra/render/backend/density/discrete_choice.h).
//
// Choose returns an element, and the probability of choosing it. An estimate
// divides by that probability, so it must be the one with which the element
// really comes out. If the two differ, the image is wrong, however many samples
// it takes. The tests check this in three ways:
//
// - The probabilities of all the elements add up to 1. The sets go from one
//   element to thousands, with weights of very different sizes.
// - The elements that come out follow their probabilities. A million choices
//   are made and counted, and the chi-square test of
//   tests/render/backend/integrator/chi_square.h compares the counts with what
//   the probabilities predict.
// - The ends hold. The numbers 0 and 1 choose an element that has a weight. An
//   element of weight 0 never comes out. A set without weight has no table.

#include "umbra/render/backend/density/discrete_choice.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "chi_square.h"
#include "seeded_uniforms.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"

namespace umbra::render::backend::density {
namespace {

// What the elements of these tables are.
struct Element {
  using Rep = std::uint32_t;
};

// An element's index among the weights.
using ElementIndex = base::quantity::Index<Element>;

// The probability `cumulative` gives each element, as its choice returns it:
// the uniform at the start of each cell chooses it. 0 for an empty cell.
std::vector<float> ProbabilitiesOf(std::span<const float> cumulative) {
  std::vector<float> probabilities(cumulative.size() - 1, 0.0F);
  for (const float start : cumulative.first(cumulative.size() - 1)) {
    if (start < 1.0F) {
      const Choice<Element> choice =
          Choose<Element>(cumulative, base::quantity::UniformNumber(start));
      probabilities.at(choice.index.Position()) = choice.probability.Value();
    }
  }
  return probabilities;
}

// Every choice returns one element, so the probabilities of all of them add up
// to 1. The weights here range from 10⁻⁶ to 10⁶.
TEST(DiscreteChoiceTest, ProbabilitiesAddUpToOne) {
  integrator::testing::SeededUniforms uniforms;
  for (const std::size_t elements : {1U, 2U, 3U, 7U, 64U, 5000U}) {
    std::vector<double> weights(elements);
    // Over twelve orders of magnitude.
    std::ranges::generate(weights, [&] {
      return std::pow(
          10.0, (12.0 * static_cast<double>(uniforms.Next().Value())) - 6);
    });
    double sum = 0.0;
    for (const float probability : ProbabilitiesOf(CumulativeOf(weights))) {
      sum += static_cast<double>(probability);
    }
    // Each width is exact, or rounds once.
    EXPECT_NEAR(sum, 1.0, 1e-6) << elements << " elements";
  }
}

// What a choice returns is the width ProbabilityOf gives its element.
TEST(DiscreteChoiceTest, GivesTheProbabilityOfEachElement) {
  const std::vector<double> weights = {1.0, 0.0, 3.0, 4.0};
  const std::vector<float> cumulative = CumulativeOf(weights);
  const std::vector<float> probabilities = ProbabilitiesOf(cumulative);
  for (std::uint32_t index = 0; index < weights.size(); ++index) {
    EXPECT_EQ(ProbabilityOf(cumulative, ElementIndex(index)).Value(),
              probabilities.at(index));
  }
  EXPECT_EQ(ProbabilityOf({}, ElementIndex(0)), Probability());
}

// An element's probability is its share of the total weight. The weights 3, 0,
// 1 and 4 add up to 8, so the first has 3/8 = 0.375.
TEST(DiscreteChoiceTest, ProbabilitiesAreProportionalToTheWeights) {
  const std::vector<float> probabilities =
      ProbabilitiesOf(CumulativeOf(std::vector<double>{3.0, 0.0, 1.0, 4.0}));
  ASSERT_EQ(probabilities.size(), 4U);
  EXPECT_FLOAT_EQ(probabilities.at(0), 0.375F);
  EXPECT_FLOAT_EQ(probabilities.at(1), 0.0F);
  EXPECT_FLOAT_EQ(probabilities.at(2), 0.125F);
  EXPECT_FLOAT_EQ(probabilities.at(3), 0.5F);
}

// Each element comes out as often as its probability says. The chi-square test
// takes points of a plane, so element i becomes the points whose x is in
// [i, i + 1). That strip has an area of 1, so its density is the element's
// probability.
TEST(DiscreteChoiceTest, FollowsItsProbabilities) {
  const std::vector<float> cumulative = CumulativeOf(
      std::vector<double>{0.0, 5.0, 1.0, 0.25, 0.0, 2.0, 8.0, 0.0});
  const std::vector<float> probabilities = ProbabilitiesOf(cumulative);
  const auto sampler =
      [&](const base::math::Point2f<base::math::UnitSquare>& uniform) {
        return integrator::testing::ChartPoint(
            static_cast<double>(
                Choose<Element>(cumulative, base::math::UniformX(uniform))
                    .index.Value()) +
                static_cast<double>(uniform.y()),
            0.5);
      };
  const auto density = [&](const integrator::testing::ChartPoint& point) {
    const auto element =
        std::min(static_cast<std::size_t>(point.x()), probabilities.size() - 1);
    return integrator::testing::ChartDensity(probabilities.at(element));
  };
  EXPECT_TRUE(integrator::testing::FollowsDensity(sampler, density,
                                                  {
                                                      .min = {0.0, 0.0},
                                                      .max = {8.0, 1.0},
                                                      .columns = 8,
                                                      .rows = 1,
                                                  },
                                                  1000000));
}

// An element of weight 0 never comes out, not even at the ends of the range. 0
// chooses the first element with a weight, and the largest uniform number,
// the float just below 1, chooses the last one.
TEST(DiscreteChoiceTest, NeverChoosesAnElementOfNoWeight) {
  const std::vector<float> cumulative =
      CumulativeOf(std::vector<double>{0.0, 0.0, 2.0, 0.0, 6.0, 0.0});
  using base::quantity::UniformNumber;
  constexpr UniformNumber kLargest = base::quantity::kLargestUniformNumber;
  EXPECT_EQ(Choose<Element>(cumulative, UniformNumber(0.0F)).index,
            ElementIndex(2));
  EXPECT_EQ(Choose<Element>(cumulative, UniformNumber(0.25F)).index,
            ElementIndex(4));
  EXPECT_EQ(Choose<Element>(cumulative, kLargest).index, ElementIndex(4));
  EXPECT_FLOAT_EQ(Choose<Element>(cumulative, kLargest).probability.Value(),
                  0.75F);
}

// A set with no element, or whose weights are all 0, gives an empty table.
TEST(DiscreteChoiceTest, HasNothingToChooseWithoutAWeight) {
  EXPECT_TRUE(CumulativeOf({}).empty());
  EXPECT_TRUE(CumulativeOf(std::vector<double>{0.0, 0.0}).empty());
}

}  // namespace
}  // namespace umbra::render::backend::density
