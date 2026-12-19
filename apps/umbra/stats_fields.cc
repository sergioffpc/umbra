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

std::string Duration(double seconds) {
  return base::diagnostic::FormatDuration(
      std::chrono::duration<double>(seconds));
}

std::string Percentage(double part, double whole) {
  return std::format("{:.0}", base::quantity::ShareOf(part, whole));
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

std::string DurationPart(std::optional<double> seconds,
                         std::string_view label) {
  if (!seconds.has_value()) {
    return {};
  }
  return label.empty() ? Duration(*seconds)
                       : std::format("{} {}", label, Duration(*seconds));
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
                          std::optional<double> seconds,
                          std::string_view label) {
  if (!bytes.has_value() || !seconds.has_value() || *seconds <= 0.0) {
    return {};
  }
  const std::string rate = base::diagnostic::FormatRate(
      static_cast<double>(bytes->Value()) / *seconds, "B");
  return label.empty() ? rate : std::format("{} {}", rate, label);
}

ProductTimes ProductTimesOf(const Value& report) {
  ProductTimes times;
  for (const Value& product : Elements(report, "products")) {
    if (const Value* const denoise = Child(product, "denoise")) {
      times.denoise += Number(*denoise, "seconds").value_or(0.0);
      ++times.denoised;
    }
    if (const Value* const write = Child(product, "write")) {
      times.write += Number(*write, "seconds").value_or(0.0);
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
