// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to nlohmann/json, which writes JSON for umbra: a tree of plain
// umbra values in, one line of compact JSON out, with no exception reaching
// the caller. It writes and never parses. This file owns umbra's JSON value.
//
// JSON (RFC 8259) has six kinds of value: null, true and false, numbers,
// strings, arrays (ordered lists of values) and objects (lists of members,
// each a name and a value). A JSON text is UTF-8. A value here keeps the
// members of an object in the order they were added, so that a line reads in
// the order its writer chose, and keeps integers apart from floating-point
// numbers, so that a count or a size in bytes is written as an integer, every
// digit exact, and never in an exponent form a reader may round.
//
// Compact JSON has no whitespace between tokens, and a string escapes every
// control character, the line feed included, so a value always serializes to
// one line: the unit of JSON Lines, where every line of a file is one JSON
// text that parses on its own.
//
// Strings are UTF-8, but text that reaches a report may not be: a file path
// is any sequence of bytes but '/' and NUL, and a device's model comes from
// its driver. A byte sequence that is not UTF-8 is written with U+FFFD, the
// replacement character, in its place, so the line stays valid JSON.
//
// Sources:
// - T. Bray (ed.), "The JavaScript Object Notation (JSON) Data Interchange
//   Format", RFC 8259, IETF, 2017, https://www.rfc-editor.org/rfc/rfc8259;
//   the grammar, and UTF-8 as the encoding of a JSON text (section 8.1).
// - The Unicode Consortium, "The Unicode Standard", Version 16.0, 2024,
//   section 3.9 (U+FFFD Substitution of Maximal Subparts); the replacement of
//   ill-formed UTF-8.
// - "JSON Lines", https://jsonlines.org/; one JSON text per line.

#ifndef UMBRA_EXT_JSON_JSON_H_
#define UMBRA_EXT_JSON_JSON_H_

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::json {

class Value;
struct Member;

// The elements of a JSON array, in order.
using Array = std::vector<Value>;
// The members of a JSON object, in the order they are written. The writer
// gives each name once; a name given twice is written with its first value.
using Object = std::vector<Member>;

// A JSON value. Converts implicitly from the C++ types that hold one, so that
// a tree is written as nested braces:
//   Object{{"frame", 1}, {"seconds", 19.7}, {"scene", path}}
class Value {
 public:
  // The kinds of value, as std::variant alternatives: null, a boolean, a
  // signed or an unsigned integer, a double, a UTF-8 string (any bytes; see
  // the file's description for those that are not UTF-8), an array and an
  // object.
  using Data = std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t,
                            double, std::string, Array, Object>;

  // null.
  Value() = default;

  // The constructors below are implicit, so that a tree is written as nested
  // braces (see the class).
  // NOLINTBEGIN(cppcoreguidelines-explicit-constructor): see above.
  // NOLINTBEGIN(misc-explicit-constructor): see above.
  // NOLINTBEGIN(google-explicit-constructor): see above.

  // null.
  Value(std::nullptr_t null);
  // true or false. A template, so that a pointer or an integer never
  // converts to a boolean.
  template <std::same_as<bool> Boolean>
  Value(Boolean value) : data_(value) {}
  // A signed integer, written with every digit.
  template <std::signed_integral Integer>
    requires(!std::same_as<Integer, char>)
  Value(Integer value) : data_(std::in_place_type<std::int64_t>, value) {}
  // An unsigned integer (a size in bytes, a count), written with every digit.
  template <std::unsigned_integral Integer>
    requires(!std::same_as<Integer, bool>)
  Value(Integer value) : data_(std::in_place_type<std::uint64_t>, value) {}
  // A floating-point number, written with the fewest digits that read back
  // as the same double. NaN and the infinities, which JSON cannot express,
  // are written as null.
  template <std::floating_point Number>
  Value(Number value) : data_(std::in_place_type<double>, value) {}
  // A string, copied.
  Value(std::string_view text);
  // A string, copied. A null-terminated string, so that a literal is a string
  // and never a boolean.
  Value(const char* text);
  // A string, moved in.
  Value(std::string text);
  // An array, moved in.
  Value(Array elements);
  // An object, moved in.
  Value(Object members);

  // NOLINTEND(google-explicit-constructor)
  // NOLINTEND(misc-explicit-constructor)
  // NOLINTEND(cppcoreguidelines-explicit-constructor)

  // See data_.
  [[nodiscard]] const Data& data() const UMBRA_LIFETIMEBOUND { return data_; }

 private:
  // The kind of value and its content; null when default-constructed.
  Data data_;
};

// A member of a JSON object: its name, a UTF-8 string written as strings
// are, and its value.
struct Member {
  // The name, unique within its object.
  std::string name;
  // The value the name maps to.
  Value value;
};

// The constructors that fill the variant without a template are defined
// here, where Member is complete: the variant's destructor, which they
// instantiate, destroys an Object. The templates above hand the variant
// `value` itself, a dependent argument, so that they instantiate it only
// where they are used.
inline Value::Value(std::nullptr_t /*null*/) {}
inline Value::Value(std::string_view text) : data_(std::string(text)) {}
inline Value::Value(const char* text) : data_(std::string(text)) {}
inline Value::Value(std::string text) : data_(std::move(text)) {}
inline Value::Value(Array elements) : data_(std::move(elements)) {}
inline Value::Value(Object members) : data_(std::move(members)) {}

// `value` as one line of compact JSON, without the line feed that ends a
// line of a JSON Lines file. Bytes that are not UTF-8, in strings and names,
// are written as U+FFFD. Fails with kUnavailable only when memory runs out.
[[nodiscard]] std::expected<std::string, core::Error> Serialize(
    const Value& value);

}  // namespace umbra::ext::json

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_JSON_JSON_H_
