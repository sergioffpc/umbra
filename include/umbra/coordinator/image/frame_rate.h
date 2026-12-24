// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frame rate of a scene, as the exact fraction that an image file holds. A
// sequence of images needs it to play at the right speed.
//
// The problem. A stage, a scene as OpenUSD describes it, says how many time
// codes, the steps of its timeline, pass in a second
// (include/umbra/base/quantity/time_code.h). It says so as a decimal number,
// such as 23.976. OpenEXR's framesPerSecond is not a decimal. It is a rational,
// a fraction of two whole numbers (include/umbra/base/quantity/rational.h), and
// the difference matters. The rate that people write as 23.976 is really
// 24000/1001, or 23.976023976... with no end. The person who wrote the scene
// rounded it.
//
// The solution. FrameRateOf finds the fraction that the decimal stands for:
//
//   timeCodesPerSecond    fraction
//   24                    24/1
//   12.5                  25/2
//   23.976                24000/1001    the exact NTSC rate
//   29.97                 30000/1001    the exact NTSC rate
//   23.98                 1199/50       too far from the NTSC rate
//
// NTSC is a television standard, and its rates are the only ones that umbra
// takes for rounded. Every other decimal becomes the fraction closest to it,
// with at most 1000 below the line.

#pragma once

#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Returns `time_codes_per_second`, a stage's timeCodesPerSecond, as a fraction:
// frames over the seconds that they take. Both numbers are above 0.
// - A rate within 0.002 of an NTSC rate becomes that rate. The NTSC rates are
//   24, 30, 48, 60 and 120, each slowed by 1000/1001. Rounded, they are 23.976,
//   29.97, 47.952, 59.94 and 119.88.
// - Any other rate becomes the closest fraction with a denominator of at most
//   1000. A whole rate n is n/1. A decimal of up to three places is exact too,
//   since it is a number of thousandths. Any other rate is off by at most
//   0.0005 frames per second, half the step from one thousandth to the next.
//
// Returns none for a rate that no file can hold:
// - one that is not a finite number above 0;
// - one below 1/2000 frames per second, whose closest fraction is 0;
// - one above 10⁶ frames per second.
[[nodiscard]] std::optional<base::quantity::Rational> FrameRateOf(
    base::quantity::TimeCodesPerSecond time_codes_per_second);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
