// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the names of a frame's files, include/umbra/render/outputs.h:
// the number a frame's files carry, which the implicit product and the
// report of --stats both write, so that `beauty.0012.exr` and
// `stats.0012.json` sit side by side, and the expansion of a productName's
// frame tokens.

#include "umbra/render/outputs.h"

#include <gtest/gtest.h>

#include <optional>

namespace umbra::render {
namespace {

TEST(FrameNumberTest, PadsTheWholePartAndKeepsTheFraction) {
  EXPECT_EQ(FrameNumber(1.0), "0001");
  EXPECT_EQ(FrameNumber(1001.0), "1001");
  EXPECT_EQ(FrameNumber(12.5), "0012.5");
  EXPECT_EQ(FrameNumber(123456.0), "123456");
}

TEST(FrameNumberTest, IsTheNumberOfTheImplicitProduct) {
  EXPECT_EQ(ImplicitProductFile("shots/shot010.usda", 12.5),
            "shot010.0012.5.exr");
  EXPECT_EQ(ImplicitProductFile("shots/shot010.usda", 7.0), "shot010.0007.exr");
  EXPECT_EQ(ImplicitProductFile("shots/shot010.usda", std::nullopt),
            "shot010.exr");
}

TEST(ExpandFrameTest, ExpandsEachToken) {
  EXPECT_EQ(ExpandFrame("beauty.$F4.exr", 12.0), "beauty.0012.exr");
  EXPECT_EQ(ExpandFrame("beauty.$F.exr", 12.5), "beauty.12.exr");
  EXPECT_EQ(ExpandFrame("beauty.$FF.exr", 12.5), "beauty.12.5.exr");
  EXPECT_EQ(ExpandFrame("beauty.$F4.exr", std::nullopt), "beauty.0000.exr");
}

}  // namespace
}  // namespace umbra::render
