// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the observer's table is made. See observer_table.h.
//
// 1. Integrate ȳ, and divide the three responses by the integral. Every curve
//    is linear between its samples. So its integral over a step is the mean
//    of its ends times the step.
// 2. Reduce each component of daylight to XYZ. Take two lines over a step h,
//    one from a to b and one from c to d. The integral of their product is
//    exactly h (2ac + 2bd + ad + bc) / 6.
// 3. Solve for the three weights that give the sum of components the XYZ of
//    ACEScg's white. Sum the components with those weights.

#include "observer_table.h"

#include <array>
#include <cstddef>

#include "cie_data.h"
#include "linear_solve.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::render::backend::spectrum::build {
namespace {

// The integral of `curve` over the visible range.
double IntegralOf(const Curve& curve) {
  double sum = 0.0;
  for (std::size_t end = 1; end < curve.size(); ++end) {
    sum += 0.5 * (curve.at(end - 1) + curve.at(end));
  }
  return sum * static_cast<double>(kObserverStep.Value());
}

// The integral of the product of `left` and `right` over the visible range.
double IntegralOfProduct(const Curve& left, const Curve& right) {
  double sum = 0.0;
  for (std::size_t end = 1; end < left.size(); ++end) {
    const double left_start = left.at(end - 1);
    const double left_end = left.at(end);
    const double right_start = right.at(end - 1);
    const double right_end = right.at(end);
    sum += (2.0 * left_start * right_start) + (2.0 * left_end * right_end) +
           (left_start * right_end) + (left_end * right_start);
  }
  return sum * static_cast<double>(kObserverStep.Value()) / 6.0;
}

// `curve` times `factor`.
Curve Scaled(const Curve& curve, double factor) {
  Curve scaled = curve;
  for (double& value : scaled) {
    value *= factor;
  }
  return scaled;
}

}  // namespace

std::array<ObserverSample, kObserverSamples> MakeObserver() {
  const double luminous = 1.0 / IntegralOf(kObserverY);
  const std::array<Curve, 3> responses = {
      Scaled(kObserverX, luminous),
      Scaled(kObserverY, luminous),
      Scaled(kObserverZ, luminous),
  };
  const std::array<Curve, 3> daylight = {
      kDaylightMean,
      kDaylightBlueYellow,
      kDaylightPinkGreen,
  };
  // Row by response, column by component.
  Matrix reduced{};
  Triple white{};
  for (std::size_t row = 0; row < reduced.size(); ++row) {
    for (std::size_t column = 0; column < daylight.size(); ++column) {
      reduced.at(row).at(column) =
          IntegralOfProduct(responses.at(row), daylight.at(column));
    }
    white.at(row) =
        static_cast<double>(base::colorimetry::kAcescgWhite.xyz.at(row));
  }
  const Triple shares = Solve(reduced, white);
  std::array<ObserverSample, kObserverSamples> table{};
  for (std::size_t index = 0; index < table.size(); ++index) {
    const Triple components = {
        kDaylightMean.at(index),
        kDaylightBlueYellow.at(index),
        kDaylightPinkGreen.at(index),
    };
    table.at(index) = {
        .x = static_cast<float>(responses.at(0).at(index)),
        .y = static_cast<float>(responses.at(1).at(index)),
        .z = static_cast<float>(responses.at(2).at(index)),
        .white = static_cast<float>(Dot(shares, components)),
    };
  }
  return table;
}

}  // namespace umbra::render::backend::spectrum::build
