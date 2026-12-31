// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the observer's table is made. See observer_table.h.
//
// 1. Find the area under ȳ, and divide the three responses by it. A curve is a
//    straight line between two of its samples. So the area over one step is the
//    average of its two ends times the width of the step. For ends of 2 and 4
//    and a step of 5 nm, that is 3 × 5 = 15.
// 2. Find what each of the three components of daylight adds to X, to Y and to
//    Z. That is the integral of a response times a component. Over one step h,
//    both factors are straight lines. The response goes from a to b, and the
//    component from c to d. The integral of their product is then exactly
//
//   h (2ac + 2bd + ad + bc) / 6
//
// 3. Find how much of each component white holds. The X, Y and Z of the three
//    amounts together have to be those of ACEScg's white. That is three
//    equations with three unknowns (linear_solve.h).
// 4. Add up the components in those amounts, wavelength by wavelength.

#include "observer_table.h"

#include <array>
#include <cstddef>

#include "cie_data.h"
#include "linear_solve.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::render::backend::spectrum::build {
namespace {

// The area under `curve` over the visible range, in nanometers times its unit.
double IntegralOf(const Curve& curve) {
  double sum = 0.0;
  for (std::size_t end = 1; end < curve.size(); ++end) {
    sum += 0.5 * (curve.at(end - 1) + curve.at(end));
  }
  return sum * static_cast<double>(kObserverStep.Value());
}

// The area under the product of `left` and `right` over the visible range. It
// is exact, since both are straight lines between samples (step 2 at the top of
// this file).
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
  // What each component adds to X, Y and Z: a row per response, and a column
  // per component.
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
