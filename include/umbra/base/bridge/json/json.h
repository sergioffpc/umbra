// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to nlohmann/json, which writes and reads JSON for umbra. A tree
// of plain umbra values goes in, and one line of compact JSON comes out. A
// JSON text goes in, and the same tree comes out. No exception reaches the
// caller. This file owns umbra's JSON value.
//
// JSON (RFC 8259) has six kinds of value:
// - null;
// - true and false;
// - numbers;
// - strings;
// - arrays, which are ordered lists of values;
// - objects, which are lists of members, each a name and a value.
//
// A JSON text is UTF-8. A value here keeps the members of an object in the
// order they were added. A line then reads in the order its writer chose.
// A value also keeps integers apart from floating-point numbers. A count or
// a size in bytes is then written as an integer, with every digit exact. It
// is never written in an exponent form that a reader may round.
//
// Compact JSON has no whitespace between tokens. A string escapes every
// control character, the line feed included. So a value always serializes
// to one line. One line is the unit of JSON Lines: every line of a file is
// one JSON text that parses on its own.
//
// Strings are UTF-8, but text that reaches a report may not be. A file path
// is any sequence of bytes but '/' and NUL. A device's model comes from its
// driver. The bridge writes U+FFFD, the replacement character, in place of
// a byte sequence that is not UTF-8. The line then stays valid JSON.
//
// Sources:
// - T. Bray (ed.), "The JavaScript Object Notation (JSON) Data Interchange
//   Format", RFC 8259, IETF, 2017, https://www.rfc-editor.org/rfc/rfc8259.
//   It gives the grammar, and UTF-8 as the encoding of a JSON text
//   (section 8.1).
// - The Unicode Consortium, "The Unicode Standard", Version 16.0, 2024,
//   section 3.9 (U+FFFD Substitution of Maximal Subparts). It gives the
//   replacement of ill-formed UTF-8.
// - "JSON Lines", https://jsonlines.org/. It gives one JSON text per line.
//
// `umbra stats` reads the stats report with Parse
// (docs/adr/0073-umbra-stats-shows-a-runs-report.md).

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
// the text's order. An integer of the text is unsigned when it is not
// negative, and signed otherwise. Any other number is a double. Fails with
// kInvalidArgument, naming the line and column at fault, when `text` is not
// one JSON text of valid UTF-8, or nests arrays and objects more than 64
// levels deep. Fails with kUnavailable when memory runs out.
[[nodiscard]] std::expected<Value, core::Error> Parse(std::string_view text);

// The value of the member `name` of `object`, or null when `object` is not
// an object or has no such member. With a name given twice, the first
// member wins, as in Serialize.
[[nodiscard]] const Value* UMBRA_NULLABLE
Find(const Value& object UMBRA_LIFETIMEBOUND, std::string_view name);

}  // namespace umbra::base::bridge::json

UMBRA_ASSUME_NONNULL_END
