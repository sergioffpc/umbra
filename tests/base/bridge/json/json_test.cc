// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the nlohmann/json bridge reads JSON
// (include/umbra/base/bridge/json/json.h). The tests check that:
// - an object keeps its members in the text's order;
// - an integer keeps its kind and every digit, apart from a double;
// - a text that is not JSON fails, and names the line and column at fault;
// - a text nested deeper than the bound fails, before it is converted;
// - Find gives a member's value, and null when there is none;
// - a parsed value serializes back to the text it came from.

#include "umbra/base/bridge/json/json.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <variant>

#include "umbra/base/core/error.h"

namespace umbra::base::bridge::json {
namespace {

using ::umbra::base::core::ErrorCode;

// An object keeps its members in the text's order, and does not sort them.
// The names b, a and c come back as b, a and c.
TEST(JsonParseTest, KeepsTheMembersInTheTextsOrder) {
  const auto value = Parse(R"({"b": 1, "a": 2, "c": 3})");
  ASSERT_TRUE(value.has_value()) << value.error().message();
  const auto* const members = std::get_if<Object>(&value->data());
  ASSERT_NE(members, nullptr);
  ASSERT_EQ(members->size(), 3U);
  EXPECT_EQ(members->at(0).name, "b");
  EXPECT_EQ(members->at(1).name, "a");
  EXPECT_EQ(members->at(2).name, "c");
}

// A number keeps its kind and every digit. The largest 64-bit integer, -3 and
// 2.5 come back as an unsigned integer, a signed one and a double. A double
// cannot hold the first exactly.
TEST(JsonParseTest, KeepsTheKindOfEachNumber) {
  const auto value =
      Parse(R"({"bytes": 18446744073709551615, "delta": -3, "seconds": 2.5})");
  ASSERT_TRUE(value.has_value()) << value.error().message();
  const Value* const bytes = Find(*value, "bytes");
  const Value* const delta = Find(*value, "delta");
  const Value* const seconds = Find(*value, "seconds");
  ASSERT_NE(bytes, nullptr);
  ASSERT_NE(delta, nullptr);
  ASSERT_NE(seconds, nullptr);
  EXPECT_EQ(std::get<std::uint64_t>(bytes->data()), UINT64_MAX);
  EXPECT_EQ(std::get<std::int64_t>(delta->data()), -3);
  EXPECT_EQ(std::get<double>(seconds->data()), 2.5);
}

// The other kinds of value come back as they are. One array holds a null, a
// boolean, a string and another array.
TEST(JsonParseTest, ReadsNullBooleansStringsAndArrays) {
  const auto value = Parse(R"([null, true, "cpu0", [1]])");
  ASSERT_TRUE(value.has_value()) << value.error().message();
  const auto& elements = std::get<Array>(value->data());
  ASSERT_EQ(elements.size(), 4U);
  EXPECT_TRUE(std::holds_alternative<std::nullptr_t>(elements[0].data()));
  EXPECT_TRUE(std::get<bool>(elements[1].data()));
  EXPECT_EQ(std::get<std::string>(elements[2].data()), "cpu0");
  EXPECT_EQ(std::get<Array>(elements[3].data()).size(), 1U);
}

// A text that is not JSON fails, and the message says where. The member
// "frame" has no value, so the brace at column 11 is wrong.
TEST(JsonParseTest, RefusesATextThatIsNotJson) {
  const auto value = Parse(R"({"frame": })");
  ASSERT_FALSE(value.has_value());
  EXPECT_EQ(value.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(value.error().message().find("line 1, column 11"),
            std::string::npos)
      << value.error().message();
}

// A text nested deeper than the bound fails, and does not exhaust the stack.
// 64 arrays inside each other are read, and 100000 are refused.
TEST(JsonParseTest, RefusesATextNestedTooDeep) {
  const std::string shallow = std::string(64, '[') + std::string(64, ']');
  EXPECT_TRUE(Parse(shallow).has_value());
  const std::string deep = std::string(100000, '[') + std::string(100000, ']');
  const auto value = Parse(deep);
  ASSERT_FALSE(value.has_value());
  EXPECT_EQ(value.error().code(), ErrorCode::kInvalidArgument);
}

// Parse takes one JSON text. Two objects in a row are refused.
TEST(JsonParseTest, RefusesTwoTexts) {
  EXPECT_FALSE(Parse("{} {}").has_value());
}

// Find gives the value of a member, and null when there is none. A member
// whose value is JSON's null is found. A name that the object lacks is not,
// and neither is any name in a string.
TEST(JsonFindTest, FindsAMemberAndNothingElse) {
  const auto value = Parse(R"({"frame": null, "run": {"scene": "a.usda"}})");
  ASSERT_TRUE(value.has_value()) << value.error().message();
  const Value* const run = Find(*value, "run");
  ASSERT_NE(run, nullptr);
  const Value* const scene = Find(*run, "scene");
  ASSERT_NE(scene, nullptr);
  EXPECT_EQ(std::get<std::string>(scene->data()), "a.usda");
  EXPECT_NE(Find(*value, "frame"), nullptr);
  EXPECT_EQ(Find(*value, "hints"), nullptr);
  EXPECT_EQ(Find(*scene, "scene"), nullptr);
}

// Reading a text and writing it again gives the same text. The compact line
// holds an object, an array, a null and two kinds of number.
TEST(JsonParseTest, SerializesBackToItsText) {
  const std::string text =
      R"({"schema":3,"frame":12.5,"run":{"commit":null},"hints":[]})";
  const auto value = Parse(text);
  ASSERT_TRUE(value.has_value()) << value.error().message();
  const auto written = Serialize(*value);
  ASSERT_TRUE(written.has_value()) << written.error().message();
  EXPECT_EQ(*written, text);
}

}  // namespace
}  // namespace umbra::base::bridge::json
