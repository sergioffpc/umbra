// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the nlohmann/json bridge converts between umbra's JSON value and
// nlohmann's, and between nlohmann's and text.
// include/umbra/base/bridge/json/json.h explains values, compact lines, and the
// replacement of bytes that are not UTF-8.
//
// A value serializes in three steps:
// 1. Convert the tree into nlohmann's ordered_json, each value after the values
//    it holds. An ordered_json keeps the members of an object in the order they
//    were added. nlohmann's plain json sorts them by name.
// 2. Write the tree as text with no indent, so with no space and no line break.
//    nlohmann's `replace` error handler writes U+FFFD for each piece of text
//    that is not UTF-8, instead of throwing.
// 3. Catch what nlohmann may still throw, std::bad_alloc, as a core::Error.
//
// A text parses in two steps:
// 1. nlohmann parses the text into an ordered_json, whose objects keep the
//    text's order. It throws parse_error, naming the line and column at fault,
//    on a text that is not JSON or not UTF-8. A callback of the bridge refuses
//    a text nested deeper than kMaxDepth.
// 2. Convert the tree into umbra's value. nlohmann keeps an integer that is not
//    negative as unsigned, a negative one as signed, and any other number as a
//    double. Each becomes the same kind of umbra value.

#include "umbra/base/bridge/json/json.h"

#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <variant>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

namespace umbra::base::bridge::json {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// nlohmann's value, with objects in insertion order.
using Json = nlohmann::ordered_json;

// The width of an indent. A negative width writes the compact form, on one
// line.
constexpr int kCompact = -1;

Json ToJson(const Value& value);

// Converts a scalar (null, a boolean, a number or a string) into nlohmann's
// value.
template <typename Scalar>
Json ToJson(const Scalar& scalar) {
  return Json(scalar);
}

// Converts an array into nlohmann's, element by element.
Json ToJson(const Array& elements) {
  Json array = Json::array();
  for (const Value& element : elements) {
    array.push_back(ToJson(element));
  }
  return array;
}

// Converts an object into nlohmann's, member by member, in order. A name
// given twice keeps its first value.
Json ToJson(const Object& members) {
  Json object = Json::object();
  for (const Member& member : members) {
    object.emplace(member.name, ToJson(member.value));
  }
  return object;
}

// Converts `value` into nlohmann's value, by the kind it holds.
Json ToJson(const Value& value) {
  return std::visit([](const auto& data) { return ToJson(data); },
                    value.data());
}

// The deepest nesting of arrays and objects that Parse takes. The
// conversion recurses once per level, so the bound keeps a hostile text from
// exhausting the stack. umbra's own files nest a few levels deep.
constexpr int kMaxDepth = 64;

// What Parse throws for a text nested deeper than kMaxDepth.
class TooDeep : public std::exception {
 public:
  [[nodiscard]] const char* what() const noexcept override {
    return "arrays and objects nest too deep";
  }
};

// The callback of nlohmann's parser. It throws TooDeep at a value nested
// deeper than kMaxDepth, and keeps every value.
bool ShouldKeep(int depth, Json::parse_event_t /*event*/, Json& /*parsed*/) {
  if (depth > kMaxDepth) {
    throw TooDeep();
  }
  return true;
}

Value FromJson(const Json& json);

// Converts nlohmann's array into umbra's, element by element.
// NOLINTNEXTLINE(misc-no-recursion): Parse bounds the depth to kMaxDepth.
Array ArrayOf(const Json& json) {
  Array elements;
  elements.reserve(json.size());
  for (const Json& element : json) {
    elements.push_back(FromJson(element));
  }
  return elements;
}

// Converts nlohmann's object into umbra's, member by member, in order.
// NOLINTNEXTLINE(misc-no-recursion): Parse bounds the depth to kMaxDepth.
Object ObjectOf(const Json& json) {
  Object members;
  members.reserve(json.size());
  for (const auto& [name, member] : json.items()) {
    members.push_back({.name = name, .value = FromJson(member)});
  }
  return members;
}

// Converts nlohmann's scalar `json` into umbra's value: a boolean, a number
// of the kind nlohmann keeps, or a string. Null, and a binary value, which
// no JSON text holds, become null.
Value ScalarOf(const Json& json) {
  if (json.is_boolean()) {
    return json.get<bool>();
  }
  if (json.is_number_unsigned()) {
    return json.get<std::uint64_t>();
  }
  if (json.is_number_integer()) {
    return json.get<std::int64_t>();
  }
  if (json.is_number_float()) {
    return json.get<double>();
  }
  if (json.is_string()) {
    return json.get<std::string>();
  }
  return nullptr;
}

// Converts nlohmann's `json` into umbra's value, by the kind it holds. It
// recurses once per level of nesting, which Parse bounds.
// NOLINTNEXTLINE(misc-no-recursion): Parse bounds the depth to kMaxDepth.
Value FromJson(const Json& json) {
  if (json.is_array()) {
    return ArrayOf(json);
  }
  if (json.is_object()) {
    return ObjectOf(json);
  }
  return ScalarOf(json);
}

}  // namespace

std::expected<std::string, Error> Serialize(const Value& value) {
  try {
    return ToJson(value).dump(kCompact, ' ', /*ensure_ascii=*/false,
                              Json::error_handler_t::replace);
  } catch (const std::exception& error) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("nlohmann/json: cannot serialize: {}", error.what())));
  }
}

std::expected<Value, Error> Parse(std::string_view text) {
  try {
    return FromJson(Json::parse(text, ShouldKeep));
  } catch (const TooDeep& error) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("not JSON umbra reads: {}, beyond {} levels",
                          error.what(), kMaxDepth)));
  } catch (const Json::parse_error& error) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("not JSON: {}", error.what())));
  } catch (const std::exception& error) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("nlohmann/json: cannot parse: {}", error.what())));
  }
}

const Value* UMBRA_NULLABLE Find(const Value& object, std::string_view name) {
  const auto* const members = std::get_if<Object>(&object.data());
  if (members == nullptr) {
    return nullptr;
  }
  for (const Member& member : *members) {
    if (member.name == name) {
      return &member.value;
    }
  }
  return nullptr;
}

}  // namespace umbra::base::bridge::json
