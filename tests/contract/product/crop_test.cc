// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the crop (see include/umbra/contract/product/crop.h): how its text
// is read and written, and which pixels it holds of an image. The crop counts
// its rows down from the top, as an image viewer does, and NDC counts up, so a
// missed flip of y would give the rows of the other half of the image.

#include "umbra/contract/product/crop.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::product {
namespace {

using base::core::ErrorCode;

// The image's resolution, 8 pixels wide and 4 high.
constexpr std::array<std::int32_t, 2> kResolution{8, 4};

// A crop reads as its width and height, then its left and top pixel.
TEST(ParseCropTest, ReadsTheSizeThenTheOffset) {
  const auto crop = ParseCrop("256x128+812+440");

  ASSERT_TRUE(crop.has_value()) << crop.error().message();
  EXPECT_EQ(*crop, (Crop{.size = {256, 128}, .offset = {812, 440}}));
}

// An offset may be negative, to reach the overscan of a product.
TEST(ParseCropTest, ReadsANegativeOffset) {
  const auto crop = ParseCrop("16x8-16+0");

  ASSERT_TRUE(crop.has_value()) << crop.error().message();
  EXPECT_EQ(*crop, (Crop{.size = {16, 8}, .offset = {-16, 0}}));
}

// A width or a height below 1 holds no pixel, and is refused.
TEST(ParseCropTest, RefusesASizeBelowOne) {
  for (const std::string_view text : {"0x8+0+0", "8x0+0+0"}) {
    const auto crop = ParseCrop(text);

    ASSERT_FALSE(crop.has_value()) << text;
    EXPECT_EQ(crop.error().code(), ErrorCode::kInvalidArgument);
    EXPECT_NE(crop.error().message().find("at least 1"), std::string::npos)
        << crop.error().message();
  }
}

// Text of another form is refused, and the error shows the form.
TEST(ParseCropTest, RefusesAnotherForm) {
  for (const std::string_view text :
       {"", "256x256", "256x256+812", "812,440,256,256", "256x256+812+440+1",
        "256X256+812+440", "-256x256+812+440", "256x256+812+440 ",
        "256x256++812+440", "256x256+8.5+440"}) {
    const auto crop = ParseCrop(text);

    ASSERT_FALSE(crop.has_value()) << text;
    EXPECT_EQ(crop.error().code(), ErrorCode::kInvalidArgument);
    EXPECT_NE(crop.error().message().find("WxH+X+Y"), std::string::npos)
        << crop.error().message();
  }
}

// The text of a crop reads back to the same crop, a negative offset included.
TEST(CropTextTest, WritesWhatParseCropReads) {
  EXPECT_EQ(CropText({.size = {256, 128}, .offset = {812, 440}}),
            "256x128+812+440");
  EXPECT_EQ(CropText({.size = {16, 8}, .offset = {-16, -4}}), "16x8-16-4");
}

// The crop's window in NDC holds the crop's pixels and no other. The top left
// quarter of the 8 × 4 image is the columns 0 to 3 of the rows 0 and 1.
TEST(CropWindowTest, HoldsTheCropsPixelsWithYFlipped) {
  const std::array<float, 4> ndc =
      CropWindowNdc({.size = {4, 2}, .offset = {0, 0}}, kResolution);

  EXPECT_EQ(PixelWindowOf(kResolution, ndc),
            (PixelWindow{.first = {0, 0}, .end = {4, 2}}));
}

// A crop of one pixel, away from every edge, holds that pixel alone.
TEST(CropWindowTest, HoldsOnePixel) {
  const std::array<float, 4> ndc =
      CropWindowNdc({.size = {1, 1}, .offset = {5, 2}}, kResolution);

  EXPECT_EQ(PixelWindowOf(kResolution, ndc),
            (PixelWindow{.first = {5, 2}, .end = {6, 3}}));
}

// The window fits an image of another resolution in proportion. The columns
// 2 and 3 of the 8 × 4 image are the columns 4 to 7 of a 16 × 8 one.
TEST(CropWindowTest, FitsAnImageOfAnotherResolution) {
  const std::array<float, 4> ndc =
      CropWindowNdc({.size = {2, 1}, .offset = {2, 1}}, kResolution);

  EXPECT_EQ(PixelWindowOf({16, 8}, ndc),
            (PixelWindow{.first = {4, 2}, .end = {8, 4}}));
}

// The part that two windows both cover. The left half and the top half of the
// image share its top left quarter.
TEST(IntersectWindowsTest, KeepsThePartBothCover) {
  const std::array<float, 4> both =
      IntersectWindows({0.0F, 0.0F, 0.5F, 1.0F}, {0.0F, 0.5F, 1.0F, 1.0F});

  EXPECT_EQ(PixelWindowOf(kResolution, both),
            (PixelWindow{.first = {0, 0}, .end = {4, 2}}));
}

// Two windows that do not meet leave no pixel.
TEST(IntersectWindowsTest, LeavesNoPixelOfWindowsApart) {
  const std::array<float, 4> both =
      IntersectWindows({0.0F, 0.0F, 0.25F, 1.0F}, {0.75F, 0.0F, 1.0F, 1.0F});

  EXPECT_TRUE(PixelWindowOf(kResolution, both).IsEmpty());
}

}  // namespace
}  // namespace umbra::contract::product
