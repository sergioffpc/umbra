// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the image plane's coordinates (see
// include/umbra/contract/product/image.h): the pixels a data window covers, by
// their centers in UsdRender's NDC. The tests of the rays the camera casts
// check a sample's own NDC, with its y flipped (camera_rays_test.cc).
//
// A data window covers the pixels whose centers lie in it, edges included.
// NDC's y runs up, and pixel rows run down. The tests use an 8×4 image,
// whose centers sit at u = (i + 1/2) / 8 and v = 1 − (j + 1/2) / 4. They
// place windows on, between and beyond those centers. A wrong half-pixel, a
// missed flip of y or an excluded edge would each give a different window.

#include "umbra/contract/product/image.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace umbra::contract::product {
namespace {

// The image's resolution, 8 pixels wide and 4 high. Its centers lie 1/8
// apart in u and 1/4 apart in v.
constexpr std::array<std::int32_t, 2> kResolution{8, 4};

// The full window [0, 1]² covers every pixel of the image.
TEST(PixelWindowOfTest, IncludesEveryPixelOfTheFullWindow) {
  const PixelWindow window =
      PixelWindowOf(kResolution, {0.0F, 0.0F, 1.0F, 1.0F});

  EXPECT_EQ(window,
            (PixelWindow{.x_min = 0, .y_min = 0, .x_end = 8, .y_end = 4}));
}

// A window within the image crops it to the pixels whose centers lie in
// the window. The lower left quarter gives columns 0 to 3, and rows 2 and 3
// once y is flipped.
TEST(PixelWindowOfTest, CropsToThePixelsWhoseCentersLieInTheWindow) {
  // Centers at x = 0.0625 + 0.125 i and y = 0.875 − 0.25 j, from the top.
  const PixelWindow window =
      PixelWindowOf(kResolution, {0.0F, 0.0F, 0.5F, 0.5F});

  EXPECT_EQ(window,
            (PixelWindow{.x_min = 0, .y_min = 2, .x_end = 4, .y_end = 4}));
}

// A pixel whose center lies on the window's edge is included.
TEST(PixelWindowOfTest, IncludesAPixelWhoseCenterIsOnTheEdge) {
  // 0.1875 is the center of column 1. 0.375 is the center of row 2 from the
  // bottom, which is row 1 from the top.
  const PixelWindow window =
      PixelWindowOf(kResolution, {0.1875F, 0.375F, 0.6875F, 0.625F});

  EXPECT_EQ(window,
            (PixelWindow{.x_min = 1, .y_min = 1, .x_end = 6, .y_end = 3}));
}

// A window beyond [0, 1]² overscans: it covers pixels at negative
// coordinates and beyond the resolution.
TEST(PixelWindowOfTest, OverscansBeyondTheResolution) {
  // A quarter of the resolution more on each side: 2 columns and 1 row.
  const PixelWindow window =
      PixelWindowOf(kResolution, {-0.25F, -0.25F, 1.25F, 1.25F});

  EXPECT_EQ(window,
            (PixelWindow{.x_min = -2, .y_min = -1, .x_end = 10, .y_end = 5}));
}

// A window that holds no pixel center covers no pixel, even when it is not
// empty in NDC.
TEST(PixelWindowOfTest, IsEmptyWhenNoCenterLiesInTheWindow) {
  // Between the centers of columns 0 and 1.
  const PixelWindow window =
      PixelWindowOf(kResolution, {0.07F, 0.0F, 0.18F, 1.0F});

  EXPECT_TRUE(window.IsEmpty());
}

// An inverted window covers no pixel: a window whose xmax is below its
// xmin holds no center.
TEST(PixelWindowOfTest, IsEmptyForAnInvertedWindow) {
  EXPECT_TRUE(PixelWindowOf(kResolution, {0.75F, 0.0F, 0.25F, 1.0F}).IsEmpty());
}

}  // namespace
}  // namespace umbra::contract::product
