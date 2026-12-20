// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A stage's frame rate, as the exact fraction that a render product's file
// records (include/umbra/coordinator/image/product_file.h). USD gives a stage's
// timeCodesPerSecond as a double. OpenEXR's framesPerSecond is a rational:
// frames over seconds.
//
// A frame rate is a base::quantity::Rational
// (include/umbra/base/quantity/rational.h): its numerator counts frames, and
// its denominator the seconds they take. That file says why an NTSC rate
// needs one.

#pragma once

#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Returns the exact rate of `time_codes_per_second`, a stage's
// timeCodesPerSecond:
// - A rate within 0.002 of an NTSC rate is that rate. The NTSC rates are
//   24, 30, 48, 60 and 120 slowed by 1000/1001: 23.976, 29.97, 47.952,
//   59.94 and 119.88. A rate written as a rounded decimal means the exact
//   one, so 23.976 becomes 24000/1001.
// - Any other rate becomes the closest fraction of at most 1000 seconds.
//   An integer rate is exact as n/1. A decimal of up to three places is
//   exact too: 12.5 is 25/2. Any other rate is within 0.0005 frames per
//   second, since a fraction over 1000 lies that close to every rate. That
//   is finer than a rate is authored.
// The rate is above 0: both its terms are. None when the rate:
// - is not finite or not above 0, which maps no time code to a second;
// - is below 1/2000 frames per second, whose closest fraction is 0;
// - is above 10⁶ frames per second, whose fraction would not fit.
[[nodiscard]] std::optional<base::quantity::Rational> FrameRateOf(
    base::quantity::TimeCodesPerSecond time_codes_per_second);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
