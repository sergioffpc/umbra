// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats` shares between showing one run and comparing two
// (apps/umbra/stats_view.h, apps/umbra/stats_compare.h):
// - the fields of a stats file, read. Each takes the object and the
//   member's name. It gives nothing when the member is absent, null, or of
//   another kind (apps/umbra/diagnostics.md lists the fields);
// - the parts of a line, with the numbers formatted as the log formats them
//   (include/umbra/base/diagnostic/number_format.h). A part that lacks its
//   figure is empty, and Joined leaves it out;
// - the text, laid out a line at a time.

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

// The share `part` is of `whole`, as a whole percentage, or 0% of no time.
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

// The part of a line that a bare count makes, or empty without it.
[[nodiscard]] std::string NumberPart(std::optional<std::uint64_t> count);

// The part of a line that a time makes, after `label` when there is one.
[[nodiscard]] std::string DurationPart(std::optional<Seconds> time,
                                       std::string_view label = {});

// The part of a line that a size makes, before `label` when there is one.
[[nodiscard]] std::string BytesPart(std::optional<base::quantity::Bytes> bytes,
                                    std::string_view label = {});

// The part of a line that `bytes` over `time` makes, a rate before `label`
// when there is one: "13.3 MB/s". Empty without either figure, or over no
// time.
[[nodiscard]] std::string BytesRatePart(
    std::optional<base::quantity::Bytes> bytes, std::optional<Seconds> time,
    std::string_view label = {});

// The scene and the render settings of the run that `report` measured:
// "examples/cornell_box.usda, /Render/final", or "unknown".
[[nodiscard]] std::string SceneOf(const base::bridge::json::Value& report);

// The build of umbra that measured `report`: "umbra 0.5.0 (a1b2c3d4e5f6)",
// without the commit when the report lacks it.
[[nodiscard]] std::string BuildOf(const base::bridge::json::Value& report);

// The text being laid out, one line at a time.
class Lines {
 public:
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
  // See Take.
  std::string text_;
};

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

// The rays some devices traced, with the samples and the time they took
// (include/umbra/contract/pass/ray_counts.h). Rays per sample tell how deep
// the paths went. Rays per second tell how fast the devices traced.
struct Rays {
  // The rays from the camera.
  std::uint64_t camera = 0;
  // The rays that paths go on along after they meet a surface.
  std::uint64_t bounce = 0;
  // The rays toward the lights.
  std::uint64_t shadow = 0;
  // The samples the rays were traced for: passes times pixels.
  std::uint64_t samples = 0;
  // The time the rays took.
  Seconds time{};

  // The rays of every kind.
  [[nodiscard]] std::uint64_t Total() const { return camera + bounce + shadow; }

  // Adds the rays, samples and time of `other`.
  Rays& operator+=(const Rays& other);
};

// The rays `device` traced over a frame whose products are `products`.
// Each of its products' samples are their passes times the product's
// pixels. Its time is its busy time: its products' time less their
// waiting. Empty when the device holds no rays, as one that sat the frame
// out, or a report without a `rays` member.
[[nodiscard]] std::optional<Rays> DeviceRaysOf(
    const base::bridge::json::Value& device,
    std::span<const base::bridge::json::Value> products);

// The rays of every device of every render node of `report`, over the
// frame's render time. Empty when no device holds rays.
[[nodiscard]] std::optional<Rays> FrameRaysOf(
    const base::bridge::json::Value& report);

// The total of `rays`, rays per sample and rays per second:
// "268.4M, 4.0 per sample, 31.7 Mrays/s". A figure over nothing is left out.
[[nodiscard]] std::string RaysText(const Rays& rays);

// Each kind's share of the rays: "camera 25%, bounce 50%, shadow 25%".
[[nodiscard]] std::string RaySharesText(const Rays& rays);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
