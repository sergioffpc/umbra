// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames `umbra render` renders: the time codes of --frames and --step,
// or of the stage, one apart by default, or the default time alone.
//
// A frame is a USD time code, at which the render delegate syncs the stage
// and the devices render every render product once; within a frame, motion
// blur spans the camera's shutter around it (see src/delegate/motion.h).
// The stage's timeCodesPerSecond maps time codes to seconds; its rate, as a
// file stores it, is an exact fraction of frames over seconds.

#ifndef UMBRA_APPS_UMBRA_FRAMES_H_
#define UMBRA_APPS_UMBRA_FRAMES_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A range of time codes, both ends included, start never after end once
// parsed.
using FrameRange = delegate::TimeCodes;

// The frames of --frames: "<start>..<end>", both included, or "<frame>"
// alone, each a time code, an integer or a decimal fraction ("12", "12.5",
// "-3") without an exponent. Fails with kInvalidArgument when a time code is
// malformed or the start follows the end.
[[nodiscard]] std::expected<FrameRange, core::Error> ParseFrames(
    std::string_view text);

// The step of --step: a time code above 0. Fails with kInvalidArgument
// otherwise.
[[nodiscard]] std::expected<double, core::Error> ParseStep(
    std::string_view text);

// The frames a render renders: the time codes from a range's start to its
// end, both included, `step` apart, or the default time alone. Each is
// rounded to a nanoframe (10⁻⁹ of a time code), so that 0.1 steps give 0.3,
// not 0.30000000000000004. Each frame is computed from its index, not by
// adding steps, so rounding errors do not accumulate over a long range.
class Frames {
 public:
  // The default time alone.
  Frames() = default;

  // The frames of `range`, `step` apart. Fails with kInvalidArgument when
  // they are more than one process renders: more than 2⁵³, past which
  // their indices are no longer exact.
  [[nodiscard]] static std::expected<Frames, core::Error> Of(
      const FrameRange& range, double step);

  // The number of frames: at least 1, at most 2⁵³. Cheap.
  [[nodiscard]] std::uint64_t count() const { return count_; }

  // The frame at `index`, below count(): none for the default time.
  [[nodiscard]] std::optional<double> At(std::uint64_t index) const;

 private:
  // The frames of `range`, `step` apart, of which there are `count`, as Of
  // has checked.
  Frames(const FrameRange& range, double step, std::uint64_t count)
      : range_(range), step_(step), count_(count) {}

  // The range, or none for the default time alone.
  std::optional<FrameRange> range_;
  // The time codes between two frames, above 0.
  double step_ = 1.0;
  // How many frames range_ gives, or 1 for the default time.
  std::uint64_t count_ = 1;
};

// The frames a render renders: those of `requested` (--frames), else the
// stage's start to end time codes, `stage`, else the default time alone,
// `step` apart. Fails with kInvalidArgument when the stage's end precedes
// its start, or the frames are more than Frames::Of allows.
[[nodiscard]] std::expected<Frames, core::Error> FramesOf(
    const std::optional<FrameRange>& requested,
    const std::optional<FrameRange>& stage, double step);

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

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_FRAMES_H_
