// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to nlohmann/json, the library that writes and reads JSON for
// umbra. JSON is a text format for data, which almost every language can read.
// This file owns umbra's JSON value.
//
// What umbra uses it for. A render writes its stats report as JSON, and `umbra
// stats` reads the report back with Parse
// (docs/adr/0073-umbra-stats-shows-a-runs-report.md). A dry run prints its plan
// as JSON.
//
// What the bridge adds. nlohmann/json throws exceptions, and has a value type
// of its own. The bridge has a plain umbra type, Value, and returns every
// failure as an error. Serialize turns a Value into one line of text. Parse
// turns a text back into a Value.
//
// A JSON value (RFC 8259) is one of six kinds:
// - null;
// - true or false;
// - a number;
// - a string;
// - an array, which is an ordered list of values;
// - an object, which is a list of members, each a name and a value.
//
// Arrays and objects hold values, which may be arrays and objects too. So a
// value is a tree. This text is an object with three members, and the third
// member holds an array:
//
//   {"frame":12,"scene":"shot.usda","seconds":[19.7,20.1]}
//
// Order. The members of an object stay in the order in which they were added. A
// person who reads the line finds them in the order that its writer chose.
//
// Numbers. JSON has one kind of number. A Value keeps integers apart from
// floating-point numbers, because a double holds whole numbers exactly only up
// to 2⁵³. A count or a size in bytes is an integer, and is written with every
// digit exact. It is never written with an exponent, which a reader may round.
//
// One line. Compact JSON has no spaces and no line breaks between its parts. A
// line break inside a string is written as the two characters \n. So a value
// always fits on one line. That is the rule of JSON Lines, a file in which
// every line is one JSON text that parses on its own.
//
// Text that is not UTF-8. A JSON text is UTF-8, but the text that umbra puts in
// a report may not be. A file path is any sequence of bytes but '/' and NUL,
// and the name of a GPU comes from its driver. The bridge writes U+FFFD, the
// replacement character, in place of each sequence of bytes that is not UTF-8.
// The line is then still valid JSON.
//
// Sources:
// - T. Bray (ed.), "The JavaScript Object Notation (JSON) Data Interchange
//   Format", RFC 8259, IETF, 2017, https://www.rfc-editor.org/rfc/rfc8259. It
//   gives the grammar, and UTF-8 as the encoding of a JSON text (section 8.1).
// - The Unicode Consortium, "The Unicode Standard", Version 16.0, 2024, section
//   3.9 (U+FFFD Substitution of Maximal Subparts). It gives the replacement of
//   ill-formed UTF-8.
// - "JSON Lines", https://jsonlines.org/. It gives one JSON text per line.

#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::json {

class Value;
struct Member;

// The elements of a JSON array, in order.
using Array = std::vector<Value>;
// The members of a JSON object, in the order they are written. The writer
// gives each name once. A name given twice is written with its first value.
using Object = std::vector<Member>;

// A JSON value. It converts implicitly from the C++ types that hold one. A
// tree is then written as nested braces:
//
//   Object{{"frame", 1}, {"seconds", 19.7}, {"scene", path}}
class Value {
 public:
  // The kinds of value, as std::variant alternatives:
  // - null;
  // - a boolean;
  // - a signed or an unsigned integer;
  // - a double;
  // - a UTF-8 string, which may hold any bytes (the file's description says
  //   how bytes that are not UTF-8 are written);
  // - an array;
  // - an object.
  using Data = std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t,
                            double, std::string, Array, Object>;

  // null.
  Value() = default;

  // The constructors below are implicit. A tree is then written as nested
  // braces (see the class).
  // NOLINTBEGIN(cppcoreguidelines-explicit-constructor): see above.
  // NOLINTBEGIN(misc-explicit-constructor): see above.
  // NOLINTBEGIN(google-explicit-constructor): see above.

  // null.
  Value(std::nullptr_t null);
  // true or false. The constructor is a template, so a pointer or an
  // integer never converts to a boolean.
  template <std::same_as<bool> Boolean>
  Value(Boolean value) : data_(value) {}
  // A signed integer, written with every digit.
  template <std::signed_integral Integer>
    requires(!std::same_as<Integer, char>)
  Value(Integer value) : data_(std::in_place_type<std::int64_t>, value) {}
  // An unsigned integer (a count), written with every digit.
  template <std::unsigned_integral Integer>
    requires(!std::same_as<Integer, bool>)
  Value(Integer value) : data_(std::in_place_type<std::uint64_t>, value) {}
  // A size, written as its whole number of bytes with every digit. JSON has
  // no units, so the name of the member that holds the size says bytes.
  Value(quantity::Bytes size);
  // A count, written as its number with every digit. The name of the
  // member that holds it says what it counts.
  template <quantity::Numbered Tag>
  Value(quantity::Count<Tag> count)
      : data_(std::in_place_type<std::uint64_t>, count.Value()) {}
  // A floating-point number, written with the fewest digits that read back
  // as the same double. JSON cannot express NaN and the infinities. They are
  // written as null.
  template <std::floating_point Number>
  Value(Number value) : data_(std::in_place_type<double>, value) {}
  // A string, copied.
  Value(std::string_view text);
  // A null-terminated string, copied. This constructor makes a literal a
  // string and never a boolean.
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
// here, where Member is complete. They instantiate the variant's destructor,
// which destroys an Object. The templates above hand the variant `value`
// itself, a dependent argument. They therefore instantiate the variant only
// where they are used.
inline Value::Value(std::nullptr_t /*null*/) {}
inline Value::Value(quantity::Bytes size)
    : data_(std::in_place_type<std::uint64_t>, size.Value()) {}
inline Value::Value(std::string_view text) : data_(std::string(text)) {}
inline Value::Value(const char* text) : data_(std::string(text)) {}
inline Value::Value(std::string text) : data_(std::move(text)) {}
inline Value::Value(Array elements) : data_(std::move(elements)) {}
inline Value::Value(Object members) : data_(std::move(members)) {}

// Returns `value` as one line of compact JSON. The line lacks the line feed
// that ends a line of a JSON Lines file. Bytes that are not UTF-8, in
// strings and names, are written as U+FFFD. Fails with kUnavailable only
// when memory runs out.
[[nodiscard]] std::expected<std::string, core::Error> Serialize(
    const Value& value);

// Parses `text`, one JSON text, into a value. An object keeps its members in
// the text's order. An integer of the text is unsigned when it is not negative,
// and signed otherwise. Any other number is a double, and so is an integer too
// large for 64 bits. Fails with kInvalidArgument, naming the line and column at
// fault, when `text` is not one JSON text of valid UTF-8. Fails with
// kInvalidArgument too when it nests arrays and objects more than 64 levels
// deep. Fails with kUnavailable when memory runs out.
[[nodiscard]] std::expected<Value, core::Error> Parse(std::string_view text);

// The value of the member `name` of `object`, or null when `object` is not
// an object or has no such member. With a name given twice, the first
// member wins, as in Serialize.
[[nodiscard]] const Value* UMBRA_NULLABLE
Find(const Value& object UMBRA_LIFETIMEBOUND, std::string_view name);

}  // namespace umbra::base::bridge::json

UMBRA_ASSUME_NONNULL_END
