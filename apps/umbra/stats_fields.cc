// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` reads the fields of a stats file and formats the parts
// of a line. See apps/umbra/stats_fields.h.

#include "stats_fields.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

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
  // A share of two times is the ratio of their counts in one unit.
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
  // A rate is bytes a second.
  const std::string rate = base::diagnostic::FormatRate(
      static_cast<double>(bytes->Value()) / time->count(), "B");
  return label.empty() ? rate : std::format("{} {}", rate, label);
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

std::string SceneOf(const Value& report) {
  const Value* const run = Child(report, "run");
  return run == nullptr ? std::string("unknown")
                        : std::format("{}, {}", Text(*run, "scene"),
                                      Text(*run, "settings"));
}

std::string BuildOf(const Value& report) {
  const Value* const run = Child(report, "run");
  if (run == nullptr) {
    return "umbra unknown";
  }
  const std::string_view commit = Text(*run, "commit");
  return commit.empty()
             ? std::format("umbra {}", Text(*run, "umbra"))
             : std::format("umbra {} ({})", Text(*run, "umbra"), commit);
}

}  // namespace umbra::stats
