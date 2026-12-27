// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the names of a frame's files
// (include/umbra/contract/product/outputs.h). They cover the number that a
// frame's files carry, the expansion of a productName's frame tokens, and the
// check that a file lies in the run directory. The
// implicit product and the stats report both carry the same number. So
// `beauty.0012.exr` and `stats.0012.json` sit side by side.

#include "umbra/contract/product/outputs.h"

#include <gtest/gtest.h>

#include <optional>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::contract::product {
namespace {

// A frame number pads the whole part to at least 4 digits and keeps the
// fraction: 1 gives 0001, 12.5 gives 0012.5, and 123456 stays whole.
TEST(FrameNumberTest, PadsTheWholePartAndKeepsTheFraction) {
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(1.0)), "0001");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(1001.0)), "1001");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(12.5)), "0012.5");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(123456.0)), "123456");
}

// The time codes on the two sides of 0 have different numbers. The sign takes
// one of the 4 characters, also when the whole part is 0. Zero has no sign.
TEST(FrameNumberTest, KeepsTheSignOfANegativeTimeCode) {
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(-0.5)), "-000.5");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(0.5)), "0000.5");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(-1.5)), "-001.5");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(0.0)), "0000");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(-0.0)), "0000");
}

// A frame number holds every digit of a time code, and never an exponent. So
// the time codes 0 and 0.00005 have different numbers.
TEST(FrameNumberTest, HasNoExponent) {
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(100000.0)), "100000");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(0.00005)), "0000.00005");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(0.000015)), "0000.000015");
  EXPECT_EQ(FrameNumber(base::quantity::TimeCode(-0.00005)), "-000.00005");
}

// The implicit product's file carries the frame number after the scene's
// stem, and no number at the default time.
TEST(FrameNumberTest, IsTheNumberOfTheImplicitProduct) {
  EXPECT_EQ(
      ImplicitProductFile("shots/shot010.usda", base::quantity::TimeCode(12.5)),
      "shot010.0012.5.exr");
  EXPECT_EQ(
      ImplicitProductFile("shots/shot010.usda", base::quantity::TimeCode(7.0)),
      "shot010.0007.exr");
  EXPECT_EQ(ImplicitProductFile("shots/shot010.usda", std::nullopt),
            "shot010.exr");
}

// Each frame token expands as it says: $F4 padded, $F whole, $FF as given.
// At the default time the tokens expand to frame 0.
TEST(ExpandFrameTest, ExpandsEachToken) {
  EXPECT_EQ(ExpandFrame("beauty.$F4.exr", base::quantity::TimeCode(12.0)),
            "beauty.0012.exr");
  EXPECT_EQ(ExpandFrame("beauty.$F.exr", base::quantity::TimeCode(12.5)),
            "beauty.12.exr");
  EXPECT_EQ(ExpandFrame("beauty.$FF.exr", base::quantity::TimeCode(12.5)),
            "beauty.12.5.exr");
  EXPECT_EQ(ExpandFrame("beauty.$F4.exr", std::nullopt), "beauty.0000.exr");
}

// The tokens that drop the fraction keep the sign, so -0.5 and 0.5 give two
// names. Zero has no sign.
TEST(ExpandFrameTest, KeepsTheSignOfANegativeTimeCode) {
  EXPECT_EQ(ExpandFrame("$F.$F4", base::quantity::TimeCode(-0.5)), "-0.-000");
  EXPECT_EQ(ExpandFrame("$F.$F4", base::quantity::TimeCode(0.5)), "0.0000");
  EXPECT_EQ(ExpandFrame("$F.$F4", base::quantity::TimeCode(-1.5)), "-1.-001");
  EXPECT_EQ(ExpandFrame("$F.$F4", base::quantity::TimeCode(0.0)), "0.0000");
}

// $FF gives the time code as it is, with every digit and never an exponent.
TEST(ExpandFrameTest, GivesTheTimeCodeWithoutAnExponent) {
  EXPECT_EQ(ExpandFrame("$FF", base::quantity::TimeCode(100000.0)), "100000");
  EXPECT_EQ(ExpandFrame("$FF", base::quantity::TimeCode(0.00005)), "0.00005");
  EXPECT_EQ(ExpandFrame("$FF", base::quantity::TimeCode(0.000015)), "0.000015");
  EXPECT_EQ(ExpandFrame("$FF", base::quantity::TimeCode(-0.5)), "-0.5");
}

// A relative name stays in the run directory, also through a directory that it
// enters and leaves again. An empty name passes: umbra names the file then.
TEST(CheckInRunDirectoryTest, AcceptsANameThatStaysInside) {
  for (const std::string_view name :
       {"beauty.$F4.exr", "color/beauty.$F4.exr", "./beauty.exr",
        "a/../beauty.$F4.exr", "a/b/../../beauty.exr", "..beauty.exr", ""}) {
    EXPECT_TRUE(CheckInRunDirectory("/Render/beauty", name).has_value())
        << name;
  }
}

// A file starts from its directory. A directory that the name enters and leaves
// again is not in the path, so nothing has to create it.
TEST(InDirectoryTest, StartsFromTheDirectory) {
  EXPECT_EQ(InDirectory("run/1-24", "color/beauty.exr"),
            "run/1-24/color/beauty.exr");
  EXPECT_EQ(InDirectory("run/1-24", "a/../beauty.exr"), "run/1-24/beauty.exr");
  EXPECT_EQ(InDirectory("", "beauty.exr"), "beauty.exr");
}

// An absolute path leads out, and so does one that climbs above the directory,
// at its start or after a directory of its own. The error names the product,
// its productName and the option that chooses the place.
TEST(CheckInRunDirectoryTest, RefusesANameThatLeadsOut) {
  for (const std::string_view name :
       {"/mnt/shots/beauty.$F4.exr", "../beauty.$F4.exr", "a/../../beauty.exr",
        "..", "/../beauty.exr"}) {
    const auto checked = CheckInRunDirectory("/Render/beauty", name);
    ASSERT_FALSE(checked.has_value()) << name;
    EXPECT_EQ(checked.error().code(), base::core::ErrorCode::kInvalidArgument);
    const std::string_view message = checked.error().message();
    EXPECT_TRUE(message.contains("/Render/beauty")) << message;
    EXPECT_TRUE(message.contains(name)) << message;
    EXPECT_TRUE(message.contains("--root")) << message;
  }
}

}  // namespace
}  // namespace umbra::contract::product
