// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` reads the fields of a stats file, and writes the parts of a
// line. What they are for is in apps/umbra/stats_fields.h.
//
// The JSON bridge keeps a number as it is written in the file: as a whole
// number without a sign, as one with a sign, or as a decimal
// (include/umbra/base/bridge/json/json.h). A figure that may have decimals
// takes any of the three. A count takes only the first.

#include "stats_fields.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "figure_marks.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::stats {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;

namespace {

// `value` as a number, whichever kind of number it holds.
std::optional<double> AsNumber(const Value& value) {
  const Value::Data& data = value.data();
  if (const auto* const whole = std::get_if<std::uint64_t>(&data)) {
    return static_cast<double>(*whole);
  }
  if (const auto* const signed_whole = std::get_if<std::int64_t>(&data)) {
    return static_cast<double>(*signed_whole);
  }
  if (const auto* const number = std::get_if<double>(&data)) {
    return *number;
  }
  return std::nullopt;
}

}  // namespace

std::optional<double> Number(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  return member == nullptr ? std::nullopt : AsNumber(*member);
}

std::optional<Seconds> TimeOf(const Value& object, std::string_view name) {
  // A report holds a time as a number of seconds.
  return Number(object, name).transform([](double number) {
    return Seconds(number);
  });
}

std::optional<std::uint64_t> Count(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  if (member == nullptr) {
    return std::nullopt;
  }
  if (const auto* const whole = std::get_if<std::uint64_t>(&member->data())) {
    return *whole;
  }
  return std::nullopt;
}

std::optional<base::quantity::Bytes> Size(const Value& object,
                                          std::string_view name) {
  return Count(object, name).transform([](std::uint64_t count) {
    return base::quantity::Bytes(count);
  });
}

std::string_view Text(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  const auto* const text =
      member == nullptr ? nullptr : std::get_if<std::string>(&member->data());
  return text == nullptr ? std::string_view() : std::string_view(*text);
}

std::span<const Value> Elements(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  const auto* const elements =
      member == nullptr ? nullptr : std::get_if<Array>(&member->data());
  return elements == nullptr ? std::span<const Value>()
                             : std::span<const Value>(*elements);
}

const Value* UMBRA_NULLABLE Child(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  return member != nullptr && std::holds_alternative<Object>(member->data())
             ? member
             : nullptr;
}

std::string Duration(Seconds time) {
  return base::diagnostic::FormatDuration(time);
}

std::string Percentage(Seconds part, Seconds whole) {
  // Both times are in seconds, so the ratio of their counts is the share.
  return std::format("{:.0}",
                     base::quantity::ShareOf(part.count(), whole.count()));
}

std::string Counted(std::uint64_t count, std::string_view singular,
                    std::string_view plural) {
  return std::format("{} {}", base::diagnostic::FormatCount(count),
                     base::diagnostic::Plural(count, singular, plural));
}

std::string Joined(std::initializer_list<std::string> parts) {
  std::string line;
  for (const std::string& part : parts) {
    if (!part.empty()) {
      line += line.empty() ? part : ", " + part;
    }
  }
  return line;
}

std::string CountPart(std::optional<std::uint64_t> count,
                      std::string_view singular, std::string_view plural) {
  return count.has_value() ? Counted(*count, singular, plural) : std::string();
}

std::string NumberPart(std::optional<std::uint64_t> count) {
  return count.has_value() ? base::diagnostic::FormatCount(*count)
                           : std::string();
}

std::string DurationPart(std::optional<Seconds> time, std::string_view label) {
  if (!time.has_value()) {
    return {};
  }
  return label.empty() ? Duration(*time)
                       : std::format("{} {}", label, Duration(*time));
}

std::string BytesPart(std::optional<base::quantity::Bytes> bytes,
                      std::string_view label) {
  if (!bytes.has_value()) {
    return {};
  }
  return label.empty() ? std::format("{}", *bytes)
                       : std::format("{} {}", *bytes, label);
}

std::string BytesRatePart(std::optional<base::quantity::Bytes> bytes,
                          std::optional<Seconds> time, std::string_view label) {
  if (!bytes.has_value() || !time.has_value() || *time <= Seconds::zero()) {
    return {};
  }
  // `time` counts seconds, so this is bytes per second.
  const std::string rate = base::diagnostic::FormatRate(
      static_cast<double>(bytes->Value()) / time->count(), "B");
  return label.empty() ? rate : std::format("{} {}", rate, label);
}

Throttle& Throttle::operator+=(const Throttle& other) {
  const bool known = time.has_value() && other.time.has_value();
  const Seconds sum = time.value_or(Seconds()) + other.time.value_or(Seconds());
  time = known || sum > Seconds::zero() ? std::optional(sum) : std::nullopt;
  if (reason.empty()) {
    reason = other.reason;
  } else if (!other.reason.empty() && !reason.contains(other.reason)) {
    reason += " and " + other.reason;
  }
  return *this;
}

Throttle ThrottleOf(const Value& device) {
  return {
      .time = TimeOf(device, "throttled_seconds"),
      .reason = std::string(Text(device, "throttle_reason")),
  };
}

std::string ThrottleText(const Throttle& throttle) {
  return Joined({DurationPart(throttle.time), throttle.reason});
}

ProductTimes ProductTimesOf(const Value& report) {
  ProductTimes times;
  for (const Value& product : Elements(report, "products")) {
    if (const Value* const denoise = Child(product, "denoise")) {
      times.denoise += TimeOf(*denoise, "seconds").value_or(Seconds());
      ++times.denoised;
    }
    if (const Value* const write = Child(product, "write")) {
      times.write += TimeOf(*write, "seconds").value_or(Seconds());
    }
  }
  return times;
}

std::string LearningLine(const Value& report, Seconds whole) {
  const Value* const UMBRA_NULLABLE guiding = Child(report, "guiding");
  if (guiding == nullptr) {
    return {};
  }
  const Seconds time = TimeOf(*guiding, "learning_seconds").value_or(Seconds());
  const std::string_view outcome = Text(*guiding, "outcome");
  return Joined({
      std::format("{} ({})", Duration(time), Percentage(time, whole)),
      CountPart(Count(*guiding, "light_samples"), "light sample",
                "light samples"),
      outcome == "no_light" ? std::string("no light found, unguided")
                            : std::string(outcome),
  });
}

std::string SceneOf(const Value& report) {
  const Value* const run = Child(report, "run");
  return run == nullptr ? std::string("unknown")
                        : std::format("{}, {}", Text(*run, "scene"),
                                      Text(*run, "settings"));
}

std::string_view BuildTypeOf(const Value& report) {
  const Value* const run = Child(report, "run");
  return run == nullptr ? std::string_view() : Text(*run, "build_type");
}

std::string BuildOf(const Value& report) {
  const Value* const run = Child(report, "run");
  if (run == nullptr) {
    return "umbra unknown";
  }
  const std::string details = Joined({
      std::string(Text(*run, "commit")),
      std::string(BuildTypeOf(report)),
  });
  return details.empty()
             ? std::format("umbra {}", Text(*run, "umbra"))
             : std::format("umbra {} ({})", Text(*run, "umbra"), details);
}

std::string Lines::Mark(std::string figure, Attention attention) const {
  if (figure.empty() || style_ == MarkStyle::kNone ||
      attention == Attention::kNormal) {
    return figure;
  }
  return diagnostics::Marked(figure);
}

Rays& Rays::operator+=(const Rays& other) {
  camera += other.camera;
  bounce += other.bounce;
  shadow += other.shadow;
  samples += other.samples;
  time += other.time;
  return *this;
}

std::optional<Rays> DeviceRaysOf(const Value& device,
                                 std::span<const Value> products) {
  const Value* const traced = Child(device, "rays");
  if (traced == nullptr) {
    return std::nullopt;
  }
  Rays rays{
      .camera = Count(*traced, "camera").value_or(0),
      .bounce = Count(*traced, "bounce").value_or(0),
      .shadow = Count(*traced, "shadow").value_or(0),
  };
  // The device lists its products in the order the frame does. So the two lists
  // go side by side, and each product finds its pixels.
  for (const auto& [product, frame_product] :
       std::views::zip(Elements(device, "products"), products)) {
    rays.samples += Count(product, "passes").value_or(0) *
                    Count(frame_product, "pixels").value_or(0);
    rays.time += TimeOf(product, "seconds").value_or(Seconds()) -
                 TimeOf(product, "waiting_seconds").value_or(Seconds());
  }
  return rays;
}

namespace {

// Adds to `frame` the rays of each device of `node` that holds rays, in a
// frame whose products are `products`.
void AddNodeRays(std::optional<Rays>& frame, const Value& node,
                 std::span<const Value> products) {
  for (const Value& device : Elements(node, "devices")) {
    if (const auto rays = DeviceRaysOf(device, products)) {
      frame = frame.value_or(Rays()) += *rays;
    }
  }
}

}  // namespace

std::optional<Rays> FrameRaysOf(const Value& report) {
  std::optional<Rays> frame;
  for (const Value& node : Elements(report, "render_nodes")) {
    AddNodeRays(frame, node, Elements(report, "products"));
  }
  if (frame.has_value()) {
    frame->time = TimeOf(report, "render_seconds").value_or(Seconds());
  }
  return frame;
}

std::string RaysText(const Rays& rays) {
  const std::uint64_t total = rays.Total();
  return Joined({
      base::diagnostic::FormatCount(total),
      rays.samples > 0 ? std::format("{:.1f} per sample",
                                     static_cast<double>(total) /
                                         static_cast<double>(rays.samples))
                       : std::string(),
      rays.time > Seconds::zero()
          ? base::diagnostic::FormatRate(
                static_cast<double>(total) / rays.time.count(), "rays")
          : std::string(),
  });
}

std::string RaySharesText(const Rays& rays) {
  const auto share = [total = rays.Total()](std::uint64_t kind) {
    return total == 0 ? std::uint64_t{0} : ((kind * 100) + (total / 2)) / total;
  };
  return std::format("camera {}%, bounce {}%, shadow {}%", share(rays.camera),
                     share(rays.bounce), share(rays.shadow));
}

}  // namespace umbra::stats
