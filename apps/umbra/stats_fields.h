// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the figures of a stats file, and writes them as parts of a line. The
// two views of `umbra stats` share it: the one that shows a run
// (apps/umbra/stats_view.h), and the one that compares two
// (apps/umbra/stats_compare.h).
//
// The problem. A stats file is a JSON object (apps/umbra/stats_report.h). Many
// of its fields may be missing, or hold null: a render node that was lost sends
// no figures, and some machines cannot measure all of them. If the code that
// writes the text had to ask at each field whether it is there, the questions
// would hide the text.
//
// The solution. A missing figure passes through on its own, in three steps:
//
// - Reading. A function such as TimeOf takes an object and the name of a
//   member. It returns nothing when the member is absent, null, or of another
//   kind.
// - Parts. A line is made of parts, such as "12 ms" or "17 prims". A function
//   such as DurationPart makes one from a figure. Without the figure, the part
//   is an empty text.
// - Lines. Joined puts commas between the parts and leaves out the empty ones.
//   Lines::Add leaves out a line without text.
//
// For example, a load of 4 ms and 35 prims whose layers were not counted:
//
//   "4 ms"   ""   "35 prims"   ──Joined──▶   "4 ms, 35 prims"
//
// The numbers are written as in the log
// (include/umbra/base/diagnostic/number_format.h). apps/umbra/diagnostics.md
// lists the fields of a stats file, and what each means.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// A time of a report. A report holds a time as a number of seconds.
using Seconds = std::chrono::duration<double>;

// The number of the member `name` of `object`.
[[nodiscard]] std::optional<double> Number(
    const base::bridge::json::Value& object, std::string_view name);

// The time of the member `name` of `object`, a number of seconds.
[[nodiscard]] std::optional<Seconds> TimeOf(
    const base::bridge::json::Value& object, std::string_view name);

// The count of the member `name` of `object`: a whole number that is not
// negative.
[[nodiscard]] std::optional<std::uint64_t> Count(
    const base::bridge::json::Value& object, std::string_view name);

// The size of the member `name` of `object`, which holds a count of bytes.
[[nodiscard]] std::optional<base::quantity::Bytes> Size(
    const base::bridge::json::Value& object, std::string_view name);

// The string of the member `name` of `object`, or empty.
[[nodiscard]] std::string_view Text(const base::bridge::json::Value& object,
                                    std::string_view name);

// The elements of the array `name` of `object`, or none.
[[nodiscard]] std::span<const base::bridge::json::Value> Elements(
    const base::bridge::json::Value& object, std::string_view name);

// The object `name` of `object`, or null when it is absent or not an
// object.
[[nodiscard]] const base::bridge::json::Value* UMBRA_NULLABLE
Child(const base::bridge::json::Value& object, std::string_view name);

// The text of `time`, as the diagnostics write a duration.
[[nodiscard]] std::string Duration(Seconds time);

// The share that `part` is of `whole`, as a whole percentage: "91%". It is
// "0%" when `whole` is zero, and "100%" at most.
[[nodiscard]] std::string Percentage(Seconds part, Seconds whole);

// A count of `singular` or `plural` things: "1 layer", "35 prims".
[[nodiscard]] std::string Counted(std::uint64_t count,
                                  std::string_view singular,
                                  std::string_view plural);

// The parts of a line, joined by commas. Empty parts are left out.
[[nodiscard]] std::string Joined(std::initializer_list<std::string> parts);

// The part of a line that `count` makes, or empty without it.
[[nodiscard]] std::string CountPart(std::optional<std::uint64_t> count,
                                    std::string_view singular,
                                    std::string_view plural);

// The part of a line that a count alone makes, without a noun: "262,144".
// Empty without the count.
[[nodiscard]] std::string NumberPart(std::optional<std::uint64_t> count);

// The part of a line that a time makes, after `label` when there is one:
// "blocked 312 ms". Empty without the time.
[[nodiscard]] std::string DurationPart(std::optional<Seconds> time,
                                       std::string_view label = {});

// The part of a line that a size makes, before `label` when there is one:
// "6.5 KiB copied". Empty without the size.
[[nodiscard]] std::string BytesPart(std::optional<base::quantity::Bytes> bytes,
                                    std::string_view label = {});

// The part of a line that the rate of `bytes` over `time` makes, before `label`
// when there is one: "13.3 MB/s". Empty when either figure is missing, or when
// the time is zero.
[[nodiscard]] std::string BytesRatePart(
    std::optional<base::quantity::Bytes> bytes, std::optional<Seconds> time,
    std::string_view label = {});

// The scene and the render settings of the run that `report` measured:
// "examples/cornell_box.usda, /Render/final", or "unknown".
[[nodiscard]] std::string SceneOf(const base::bridge::json::Value& report);

// The build type of the umbra that measured `report`, such as "Release". Empty
// when the report lacks it.
[[nodiscard]] std::string_view BuildTypeOf(
    const base::bridge::json::Value& report);

// The build of umbra that measured `report`, with its commit and its build
// type: "umbra 0.5.0 (a1b2c3d4e5f6, Release)". One that the report lacks is
// left out, and the parentheses too when it lacks both.
[[nodiscard]] std::string BuildOf(const base::bridge::json::Value& report);

// Whether a figure deserves the reader's attention (apps/umbra/stats_marks.h).
enum class Attention : std::uint8_t {
  // The figure is as it should be, or high and normal.
  kNormal,
  // The figure says that something waited or went wrong.
  kMarked,
};

// How the text draws a figure that deserves attention.
enum class MarkStyle : std::uint8_t {
  // Like any other. The text has no escape sequence of umbra's. This is the
  // text of a pipe or a file.
  kNone,
  // In reverse video, on a terminal (apps/umbra/figure_marks.h).
  kReverse,
};

// The text being laid out, one line at a time.
class Lines {
 public:
  // A text without a line, whose marks are drawn as `style`.
  explicit Lines(MarkStyle style) : style_(style) {}

  // `figure`, a figure or a part of a line, drawn as `attention` and the style
  // of the marks ask. An empty figure stays empty, so its line leaves it out.
  [[nodiscard]] std::string Mark(std::string figure, Attention attention) const;

  // Adds `line` at `depth`, two spaces a level. An empty line is left out.
  void Add(int depth, std::string_view line) {
    if (line.empty()) {
      return;
    }
    text_.append(2 * static_cast<std::size_t>(depth), ' ');
    text_ += line;
    text_ += '\n';
  }

  // Adds "<label>: <value>" at `depth`, unless `value` is empty.
  void Add(int depth, std::string_view label, std::string_view value) {
    if (!value.empty()) {
      Add(depth, std::format("{}: {}", label, value));
    }
  }

  // The text laid out so far. It leaves the text empty.
  [[nodiscard]] std::string Take() { return std::move(text_); }

 private:
  // How the marks are drawn.
  MarkStyle style_;
  // See Take.
  std::string text_;
};

// How long heat or a power cap slowed a device down, or several devices summed.
struct Throttle {
  // The time slowed down. Absent when it is not known.
  std::optional<Seconds> time;
  // What slowed it down longest, "thermal" or "power". Several devices give
  // each of their reasons once: "thermal and power". Empty without any.
  std::string reason;

  // Whether the device was slowed down at all.
  [[nodiscard]] bool IsThrottled() const {
    return time.value_or(Seconds()) > Seconds::zero();
  }

  // Adds the slowdown of another device. A device that cannot tell adds no
  // time. The sum is then the time that is known, when that is more than zero.
  // Otherwise it is not known, since zero would say that no device was slowed
  // down:
  //
  //   5 s and 2 s       7 s
  //   5 s and unknown   5 s
  //   0 s and unknown   unknown
  Throttle& operator+=(const Throttle& other);
};

// How long `device` was slowed down.
[[nodiscard]] Throttle ThrottleOf(const base::bridge::json::Value& device);

// The time and the reason of `throttle`: "5.00 s, thermal".
[[nodiscard]] std::string ThrottleText(const Throttle& throttle);

// The denoise and the write of a frame's products, summed.
struct ProductTimes {
  // The time of the products' denoises.
  Seconds denoise{};
  // The products that denoise.
  std::uint64_t denoised = 0;
  // The time of the products' writes.
  Seconds write{};
};

// The denoise and the write of `report`'s products, summed.
[[nodiscard]] ProductTimes ProductTimesOf(
    const base::bridge::json::Value& report);

// The learning phase of a guided frame, from its "guiding" object: its time,
// its share of `whole`, its light samples and its outcome. Empty for a frame
// with no learning phase.
[[nodiscard]] std::string LearningLine(const base::bridge::json::Value& report,
                                       Seconds whole);

// The rays that one device or several traced, with the samples they were for
// and the time they took. The rays per sample tell how long the paths of light
// are, and the rays per second how fast the devices trace
// (include/umbra/contract/pass/ray_counts.h).
struct Rays {
  // The rays from the camera.
  std::uint64_t camera = 0;
  // The rays that paths go on along after they meet a surface.
  std::uint64_t bounce = 0;
  // The rays toward the lights.
  std::uint64_t shadow = 0;
  // The samples the rays were traced for. A pass is one sample of every pixel,
  // so these are the passes times the pixels.
  std::uint64_t samples = 0;
  // The time that the rays per second are over. DeviceRaysOf and FrameRaysOf
  // say which time it is.
  Seconds time{};

  // The rays of every kind.
  [[nodiscard]] std::uint64_t Total() const { return camera + bounce + shadow; }

  // Adds the rays, samples and time of `other`.
  Rays& operator+=(const Rays& other);
};

// The rays that `device` traced over a frame whose products are `products`. The
// report gives the passes of each product under the device, and the pixels
// under the frame. So the samples of a product are the passes of one times the
// pixels of the other. The time is the device's busy time: the time it spent on
// its products, less its waits for passes. Empty when the report holds no rays
// of the device, such as one that sat the frame out.
[[nodiscard]] std::optional<Rays> DeviceRaysOf(
    const base::bridge::json::Value& device,
    std::span<const base::bridge::json::Value> products);

// The rays of every device of every render node of `report`, summed. The
// devices trace at the same time, so their times do not add up. The time is the
// frame's render time instead. Empty when no device holds rays.
[[nodiscard]] std::optional<Rays> FrameRaysOf(
    const base::bridge::json::Value& report);

// The total of `rays`, rays per sample and rays per second:
// "268.4M, 4.0 per sample, 31.7 Mrays/s". Without samples, the rays per sample
// are left out, and without time, the rays per second.
[[nodiscard]] std::string RaysText(const Rays& rays);

// Each kind's share of the rays: "camera 25%, bounce 50%, shadow 25%". Each is
// rounded on its own, so the three may add up to 99% or 101%.
[[nodiscard]] std::string RaySharesText(const Rays& rays);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
