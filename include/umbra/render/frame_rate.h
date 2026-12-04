// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A stage's frame rate as the exact fraction a render product's file records
// (include/umbra/render/product_file.h): USD gives a stage's
// timeCodesPerSecond as a double, and OpenEXR's framesPerSecond is a
// rational, frames over seconds.

#ifndef UMBRA_RENDER_FRAME_RATE_H_
#define UMBRA_RENDER_FRAME_RATE_H_

#include <cstdint>
#include <optional>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// A frame rate as an exact fraction: `frames` frames every `seconds`
// seconds. An NTSC rate is no decimal: 23.976 frames per second is 24 slowed
// by 1000/1001, 24000 frames every 1001 seconds, which no float holds.
struct FrameRate {
  // Above 0.
  std::int32_t frames = 24;
  // Above 0.
  std::uint32_t seconds = 1;
};

// The exact rate of `time_codes_per_second`, a stage's timeCodesPerSecond:
// - a rate within 0.002 of an NTSC rate, 24, 30, 48, 60 or 120 slowed by
//   1000/1001 (23.976, 29.97, 47.952, 59.94, 119.88), is that rate
//   (24000/1001), as a rate written as a rounded decimal means it;
// - any other is the closest fraction of at most 1000 seconds: an integer
//   rate n/1, a decimal of up to three places exactly (12.5 is 25/2), and
//   any rate within 0.0005 frames per second, since a fraction over 1000
//   lies that close to every rate, finer than a rate is authored.
// None when the rate is not finite or not above 0, which maps no time code
// to a second, is below 1/2000 frames per second, whose closest fraction is
// 0, or is above 10⁶ frames per second, whose fraction would not fit.
[[nodiscard]] std::optional<FrameRate> FrameRateOf(
    double time_codes_per_second);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_FRAME_RATE_H_
