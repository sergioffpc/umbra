// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The scalar domains of the math types' property tests, which
// property_domains.h describes. Each domain draws one of its edges or a
// value from its range.

#include "property_domains.h"

#include <fuzztest/fuzztest.h>

#include <numbers>

namespace umbra::base::math::testing {

fuzztest::Domain<float> Uniforms() {
  return fuzztest::OneOf(fuzztest::ElementOf<float>({0.0F, kBelowOne}),
                         fuzztest::InRange(0.0F, kBelowOne));
}

fuzztest::Domain<double> Coordinates() {
  return fuzztest::OneOf(
      fuzztest::ElementOf<double>(
          {0.0, 1.0, -1.0, kLargestCoordinate, -kLargestCoordinate}),
      fuzztest::InRange(-kLargestCoordinate, kLargestCoordinate));
}

fuzztest::Domain<double> Scales() {
  const auto magnitude = fuzztest::OneOf(
      fuzztest::ElementOf<double>({1.0, 1.0 / kLargestScale, kLargestScale}),
      fuzztest::InRange(1.0 / kLargestScale, kLargestScale));
  return fuzztest::Map([](double size, double sign) { return sign * size; },
                       magnitude, fuzztest::ElementOf<double>({1.0, -1.0}));
}

fuzztest::Domain<quantity::Radians<double>> Angles() {
  constexpr double kQuarter = 0.5 * std::numbers::pi;
  return fuzztest::Map(
      [](double radians) { return quantity::Radians<double>(radians); },
      fuzztest::OneOf(fuzztest::ElementOf<double>(
                          {0.0, kQuarter, 2.0 * kQuarter, 3.0 * kQuarter}),
                      fuzztest::InRange(0.0, 2.0 * std::numbers::pi)));
}

}  // namespace umbra::base::math::testing
