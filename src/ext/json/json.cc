// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The nlohmann/json bridge: umbra's JSON value converted into nlohmann's and
// dumped. Values, compact lines and the replacement of bytes that are not
// UTF-8 are explained in include/umbra/ext/json/json.h.
//
// How a value serializes:
//   1. Convert the tree, depth first, into nlohmann's ordered_json, whose
//      objects keep their members in insertion order (its plain json sorts
//      them by name).
//   2. Dump it with no indent, which writes no whitespace and no line break,
//      and with the replace error handler, which writes U+FFFD for every
//      maximal subpart of ill-formed UTF-8 instead of throwing.
//   3. Catch what nlohmann may still throw, std::bad_alloc, as a core::Error.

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

// The width of an indent: negative writes the compact form, on one line.
constexpr int kCompact = -1;

Json ToJson(const Value& value);

// A scalar (null, a boolean, a number or a string) as nlohmann's value.
template <typename Scalar>
Json ToJson(const Scalar& scalar) {
  return Json(scalar);
}

// An array as nlohmann's, element by element.
Json ToJson(const Array& elements) {
  Json array = Json::array();
  for (const Value& element : elements) {
    array.push_back(ToJson(element));
  }
  return array;
}

// An object as nlohmann's, member by member, in order. A name given twice
// keeps its first value.
Json ToJson(const Object& members) {
  Json object = Json::object();
  for (const Member& member : members) {
    object.emplace(member.name, ToJson(member.value));
  }
  return object;
}

// `value` as nlohmann's value, by the kind it holds.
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
