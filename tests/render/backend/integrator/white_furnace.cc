// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the white furnace test of white_furnace.h runs. It compares every value
// of an image with the radiance of the sky, within the tolerance of Hoeffding's
// inequality.

#include "white_furnace.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace umbra::render::backend::integrator::testing {

double FurnaceTolerance(std::size_t values, std::uint32_t samples_per_pixel,
                        double largest_sample) {
  const double shares =
      2.0 * static_cast<double>(values) / kFurnaceSignificance;
  const double deviation =
      largest_sample * std::sqrt(std::log(shares) / (2.0 * samples_per_pixel));
  return deviation + (kFurnaceRounding * largest_sample);
}

::testing::AssertionResult IsWhiteFurnace(const FurnaceRender& render) {
  const std::size_t channels = render.radiance.size();
  if (channels == 0 || render.pixels.size() % channels != 0) {
    return ::testing::AssertionFailure()
           << render.pixels.size() << " values are no whole number of pixels"
           << " of " << channels << " channels";
  }
  const double tolerance = FurnaceTolerance(
      render.pixels.size(), render.samples_per_pixel, render.largest_sample);
  std::size_t outside = 0;
  std::size_t farthest = 0;
  double greatest = 0.0;
  std::size_t index = 0;
  for (const float value : render.pixels) {
    const float radiance = render.radiance.subspan(index % channels, 1).front();
    const double error =
        std::fabs(static_cast<double>(value) - static_cast<double>(radiance));
    // A NaN fails every comparison, so the negated test counts it outside.
    if (!(error <= tolerance)) {
      ++outside;
    }
    if (!(error <= greatest)) {
      greatest = error;
      farthest = index;
    }
    ++index;
  }
  if (outside > 0) {
    return ::testing::AssertionFailure()
           << outside << " values lie farther than " << tolerance
           << " from the environment's radiance; the farthest, channel "
           << farthest % channels << " of pixel " << farthest / channels
           << ", is " << render.pixels.subspan(farthest, 1).front() << " for "
           << render.radiance.subspan(farthest % channels, 1).front();
  }
  return ::testing::AssertionSuccess() << "every value within " << tolerance
                                       << ", the farthest by " << greatest;
}

}  // namespace umbra::render::backend::integrator::testing
