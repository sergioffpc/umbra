// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The nlohmann/json bridge converts umbra's JSON value into nlohmann's and
// dumps it. include/umbra/ext/json/json.h explains values, compact lines,
// and the replacement of bytes that are not UTF-8.
//
// A value serializes in three steps:
// 1. Convert the tree, depth first, into nlohmann's ordered_json. Its
//    objects keep their members in insertion order. nlohmann's plain json
//    sorts them by name.
// 2. Dump the tree with no indent, which writes no whitespace and no line
//    break. Dump it with the replace error handler too. That handler writes
//    U+FFFD for every maximal subpart of ill-formed UTF-8 instead of
//    throwing.
// 3. Catch what nlohmann may still throw, std::bad_alloc, as a
//    core::Error.

#include "umbra/ext/json/json.h"

#include <exception>
#include <expected>
#include <format>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <variant>

#include "umbra/core/error.h"

namespace umbra::ext::json {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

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

}  // namespace umbra::ext::json
