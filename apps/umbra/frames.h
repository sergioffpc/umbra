// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames that `umbra render` renders. They are the time codes of
// --frames, or else of the stage, --step apart, which is 1 by default.
// Without either range, the default time alone renders.
//
// A frame renders at a USD time code. At that time code, the render delegate
// syncs the stage, and the devices render every render product once. Within
// a frame, motion blur spans the camera's shutter around the time code (see
// include/umbra/render/frontend/delegate/motion.h). The stage's
// timeCodesPerSecond maps time codes to seconds. A file stores that rate as an
// exact fraction of frames over seconds.

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A range of time codes, both ends included. Once parsed, the start never
// follows the end.
using FrameRange = render::frontend::session::TimeCodes;

// Parses the frames of --frames: "<start>..<end>", both included, or
// "<frame>" alone. Each is a time code, an integer or a decimal fraction
// without an exponent ("12", "12.5", "-3"). Fails with kInvalidArgument when
// a time code is malformed, or when the start follows the end.
[[nodiscard]] std::expected<FrameRange, base::core::Error> ParseFrames(
    std::string_view text);

// Parses the step of --step, an interval of time codes above 0. Fails with
// kInvalidArgument otherwise.
[[nodiscard]] std::expected<base::quantity::TimeCodeInterval, base::core::Error>
ParseStep(std::string_view text);

// The frames that a render renders: the time codes from a range's start to
// its end, both included, `step` apart. Without a range, they are the
// default time alone. Each frame is rounded to a nanoframe, 10⁻⁹ of a time
// code. So steps of 0.1 give 0.3, not 0.30000000000000004. Each frame is
// computed from its index, not by adding steps. So rounding errors do not
// accumulate over a long range.
class Frames {
 public:
  // The default time alone.
  Frames() = default;

  // The frames of `range`, `step` apart. Fails with kInvalidArgument when
  // there are more than one process renders. That limit is 2⁵³, past which
  // the frame indices are no longer exact.
  [[nodiscard]] static std::expected<Frames, base::core::Error> Of(
      const FrameRange& range, base::quantity::TimeCodeInterval step);

  // The number of frames: at least 1, at most 2⁵³. Cheap.
  [[nodiscard]] std::uint64_t count() const { return count_; }

  // The time code of the frame at `index`, which is below count(). None for
  // the default time.
  [[nodiscard]] std::optional<base::quantity::TimeCode> At(
      std::uint64_t index) const;

  // The range of the frames as --frames or the stage gave it, not rounded to
  // the step. None for the default time. Cheap.
  [[nodiscard]] const std::optional<FrameRange>& range() const {
    return range_;
  }

  // The time codes between two frames, 1 for the default time. Cheap.
  [[nodiscard]] base::quantity::TimeCodeInterval step() const { return step_; }

 private:
  // The `count` frames of `range`, `step` apart. Of has checked `count`.
  Frames(const FrameRange& range, base::quantity::TimeCodeInterval step,
         std::uint64_t count)
      : range_(range), step_(step), count_(count) {}

  // The range, or none for the default time alone.
  std::optional<FrameRange> range_;
  // The time codes between two frames, above 0.
  base::quantity::TimeCodeInterval step_{1.0};
  // How many frames range_ gives, or 1 for the default time.
  std::uint64_t count_ = 1;
};

// The frames that a render renders, `step` apart. They come from
// `requested` (--frames), else from the stage's start and end time codes
// `stage`, else they are the default time alone. Fails with
// kInvalidArgument when the stage's end precedes its start. Fails the same
// when there are more frames than Frames::Of allows.
[[nodiscard]] std::expected<Frames, base::core::Error> FramesOf(
    const std::optional<FrameRange>& requested,
    const std::optional<FrameRange>& stage,
    base::quantity::TimeCodeInterval step);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
