// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames that one `umbra render` renders: at which time codes, and how
// many.
//
// The problem. An animation is a scene that changes over time. A render makes a
// picture of it at some moments, one frame for each. The user may ask for all
// of them, for some, or for every tenth one to have a quick look. And a scene
// may have no animation at all.
//
// The solution. A frame is given by its time code, a position on the scene's
// timeline (include/umbra/base/quantity/time_code.h). The frames are a range of
// time codes and a step: the first, and then one every step, up to the last.
// With `--frames=1..10 --step=4`:
//
//   time code   1    2    3    4    5    6    7    8    9    10
//               ●                   ●                   ●
//   frame       0                   1                   2
//
// Both ends are part of the range. The last time code gets a frame only when a
// step falls on it, and 10 does not here.
//
// A run directory is named after the range and the step (RunFrames in
// include/umbra/coordinator/directory/run_directory.h). So the frames of a run
// that has ended are known from its directory's name.
//
// Where the range comes from. The first of these that is there:
// 1. --frames;
// 2. the range that the scene itself states, its start and end time codes;
// 3. neither. The one frame is then at the default time, which stands for the
//    scene without its animation.
//
// The step comes from --step. Without it, the step is 1. The scene also says
// how many time codes pass in a second, which does not change what is rendered.
// Each image file stores that rate
// (include/umbra/coordinator/image/product_file.h).
//
// A frame is one time code, but motion blur needs a short span of time around
// it, while the camera's shutter is open
// (include/umbra/render/frontend/delegate/motion.h).
//
// Exact time codes. A computer cannot hold 0.1 exactly, so 3 × 0.1 gives
// 0.30000000000000004. Such a number would show in the names of the files. So
// each time code is rounded to 9 decimals, which gives 0.3. And each is
// computed from its place in the range, as start + 3 × step. Adding the step
// three times would also add up its errors, more with every frame.

#pragma once

#include <expected>
#include <optional>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::directory {

// A range of time codes, both ends included. Once parsed, the start never
// follows the end.
struct FrameRange {
  // The first time code.
  base::quantity::TimeCode start{0.0};
  // The last time code.
  base::quantity::TimeCode end{0.0};
};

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
// its end, `step` apart. Without a range, they are the default time alone. The
// object holds only the range and the step, and computes a time code when it is
// asked for one. So a range of a million frames takes no more memory than one.
class Frames {
 public:
  // The default time alone.
  Frames() = default;

  // The frames of `range`, `step` apart. Fails with kInvalidArgument when
  // there are more than a FrameCount holds, 2³² − 1. A run numbers its frames
  // with a FrameIndex (include/umbra/base/quantity/numbered.h), which holds no
  // more.
  [[nodiscard]] static std::expected<Frames, base::core::Error> Of(
      const FrameRange& range, base::quantity::TimeCodeInterval step);

  // The number of frames: at least 1. Cheap.
  [[nodiscard]] base::quantity::FrameCount count() const { return count_; }

  // The time code of the frame at `index`, which is below count(). None for
  // the default time.
  [[nodiscard]] std::optional<base::quantity::TimeCode> At(
      base::quantity::FrameIndex index) const;

  // The range as --frames or the stage gave it. Its end need not be a frame.
  // None for the default time. Cheap.
  [[nodiscard]] const std::optional<FrameRange>& range() const {
    return range_;
  }

  // The time codes between two frames, 1 for the default time. Cheap.
  [[nodiscard]] base::quantity::TimeCodeInterval step() const { return step_; }

 private:
  // The `count` frames of `range`, `step` apart. Of has computed `count`, and
  // checked it.
  Frames(const FrameRange& range, base::quantity::TimeCodeInterval step,
         base::quantity::FrameCount count)
      : range_(range), step_(step), count_(count) {}

  // The range, or none for the default time alone.
  std::optional<FrameRange> range_;
  // The time codes between two frames, above 0.
  base::quantity::TimeCodeInterval step_{1.0};
  // How many frames range_ gives, or 1 for the default time.
  base::quantity::FrameCount count_{1};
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

}  // namespace umbra::coordinator::directory

UMBRA_ASSUME_NONNULL_END
