// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the signal of an HDR10 movie, include/umbra/movie/hdr10.h. The PQ
// curve is right when it gives the signals SMPTE ST 2084's curve gives 0,
// 100, 1000 and 10000 cd/m², and when decoding undoes encoding across the
// range. The Y′CbCr conversion is right when white, black and the BT.2020
// primaries land on the codes of BT.2100's limited range, worked out by hand
// from K_R and K_B, when out-of-range signals are clamped, and when a 2 × 2
// block shares the mean of its color differences. The light levels are right
// when MaxCLL is the brightest component of any pixel and MaxFALL the
// brightest picture's mean, over pictures whose light is known.

#include "umbra/movie/hdr10.h"

#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include "umbra/ext/ffmpeg/movie.h"

namespace umbra::movie {
namespace {

// The PQ signals of 100 and 1000 cd/m² on SMPTE ST 2084's curve, to six
// places.
constexpr float kPq100 = 0.508078F;
constexpr float kPq1000 = 0.751827F;

TEST(PqTest, EncodesKnownLuminances) {
  EXPECT_NEAR(PqEncode(0.0F), 0.0F, 1e-6F);
  EXPECT_NEAR(PqEncode(100.0F), kPq100, 1e-5F);
  EXPECT_NEAR(PqEncode(1000.0F), kPq1000, 1e-5F);
  EXPECT_NEAR(PqEncode(10000.0F), 1.0F, 1e-6F);
}

TEST(PqTest, DecodesKnownSignals) {
  EXPECT_NEAR(PqDecode(kPq100), 100.0F, 0.01F);
  EXPECT_NEAR(PqDecode(kPq1000), 1000.0F, 0.1F);
  EXPECT_NEAR(PqDecode(1.0F), 10000.0F, 0.5F);
  EXPECT_NEAR(PqDecode(0.0F), 0.0F, 1e-6F);
}

TEST(PqTest, DecodingUndoesEncoding) {
  for (const float nits : {0.01F, 0.5F, 48.0F, 203.0F, 600.0F, 4000.0F}) {
    EXPECT_NEAR(PqDecode(PqEncode(nits)), nits, nits * 1e-4F) << nits;
  }
}

// The codes of a 2 × 2 picture of one color.
struct Codes {
  std::uint16_t y;
  std::uint16_t cb;
  std::uint16_t cr;
};

Codes CodesOf(const Imath::V3f& signal) {
  const std::array<Imath::V3f, 4> picture{signal, signal, signal, signal};
  YCbCrPicture planes;
  ToYCbCr420(picture, {2, 2}, planes);
  EXPECT_EQ(planes.y.size(), 4U);
  EXPECT_EQ(planes.cb.size(), 1U);
  EXPECT_EQ(planes.cr.size(), 1U);
  return {.y = planes.y.at(0), .cb = planes.cb.at(0), .cr = planes.cr.at(0)};
}

TEST(YCbCrTest, PutsBlackAndWhiteAtTheEndsOfTheLimitedRange) {
  const Codes black = CodesOf({0.0F, 0.0F, 0.0F});
  EXPECT_EQ(black.y, 64);
  EXPECT_EQ(black.cb, 512);
  EXPECT_EQ(black.cr, 512);
  const Codes white = CodesOf({1.0F, 1.0F, 1.0F});
  EXPECT_EQ(white.y, 940);
  EXPECT_EQ(white.cb, 512);
  EXPECT_EQ(white.cr, 512);
}

// Red: Y′ = 0.2627, so 876 · 0.2627 + 64 = 294.1; Cr = 0.5, the top of its
// range, 960; Cb = −0.2627 / (2 · 0.9407) = −0.13963, so 896 · Cb + 512 =
// 386.9. Blue: Y′ = 0.0593, 115.9; Cb = 0.5, 960; Cr = −0.0593 / (2 · 0.7373)
// = −0.040214, 476.0.
TEST(YCbCrTest, ConvertsThePrimariesWithTheBt2020Matrix) {
  const Codes red = CodesOf({1.0F, 0.0F, 0.0F});
  EXPECT_EQ(red.y, 294);
  EXPECT_EQ(red.cb, 387);
  EXPECT_EQ(red.cr, 960);
  const Codes blue = CodesOf({0.0F, 0.0F, 1.0F});
  EXPECT_EQ(blue.y, 116);
  EXPECT_EQ(blue.cb, 960);
  EXPECT_EQ(blue.cr, 476);
}

TEST(YCbCrTest, ClampsSignalsOutsideTheRangeAndNotANumber) {
  EXPECT_EQ(CodesOf({2.0F, 2.0F, 2.0F}).y, 940);
  EXPECT_EQ(CodesOf({-1.0F, -1.0F, -1.0F}).y, 64);
  const Codes nan =
      CodesOf({std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F});
  EXPECT_EQ(nan.y, 64);
  EXPECT_EQ(nan.cr, 512);
}

// Two red pixels and two blue ones in a block share the mean of their color
// differences: Cb = (2 · −0.13963 + 2 · 0.5) / 4 = 0.18019, so 673.4; Cr =
// (2 · 0.5 + 2 · −0.040214) / 4 = 0.22989, so 718.0. Luma stays per pixel.
TEST(YCbCrTest, AveragesTheColorDifferencesOfEachBlock) {
  const Imath::V3f red(1.0F, 0.0F, 0.0F);
  const Imath::V3f blue(0.0F, 0.0F, 1.0F);
  const std::array<Imath::V3f, 4> picture{red, blue, blue, red};
  YCbCrPicture planes;
  ToYCbCr420(picture, {2, 2}, planes);
  EXPECT_EQ(planes.y, (std::vector<std::uint16_t>{294, 116, 116, 294}));
  EXPECT_EQ(planes.cb, (std::vector<std::uint16_t>{673}));
  EXPECT_EQ(planes.cr, (std::vector<std::uint16_t>{718}));
}

// A 4 × 2 picture has two blocks, side by side.
TEST(YCbCrTest, SubsamplesChromaToHalfTheWidthAndHeight) {
  const Imath::V3f white(1.0F, 1.0F, 1.0F);
  const Imath::V3f red(1.0F, 0.0F, 0.0F);
  const std::array<Imath::V3f, 8> picture{
      white, white, red, red, white, white, red, red,
  };
  YCbCrPicture planes;
  ToYCbCr420(picture, {4, 2}, planes);
  EXPECT_EQ(planes.y.size(), 8U);
  EXPECT_EQ(planes.cb, (std::vector<std::uint16_t>{512, 387}));
  EXPECT_EQ(planes.cr, (std::vector<std::uint16_t>{512, 960}));
}

// A pixel's light level is its brightest component, so a pixel of 1000
// cd/m² red beside one of 100 cd/m² gray average 550, and a picture of 100
// cd/m² after them leaves both levels as they were.
TEST(LightLevelsTest, MeasuresTheBrightestPixelAndPictureAverage) {
  LightLevels levels;
  const std::array<Imath::V3f, 2> first{
      Imath::V3f(kPq1000, 0.0F, 0.0F),
      Imath::V3f(kPq100, kPq100, kPq100),
  };
  levels.Add(first);
  const std::array<Imath::V3f, 2> second{
      Imath::V3f(kPq100, kPq100, kPq100),
      Imath::V3f(kPq100, kPq100, kPq100),
  };
  levels.Add(second);
  const ext::ffmpeg::ContentLightLevel measured = levels.Measured();
  EXPECT_EQ(measured.max_content_light_level, 1000);
  EXPECT_EQ(measured.max_frame_average_light_level, 550);
}

TEST(LightLevelsTest, IsZeroForBlackOrNoPictures) {
  LightLevels levels;
  EXPECT_EQ(levels.Measured().max_content_light_level, 0);
  const std::array<Imath::V3f, 1> black{Imath::V3f(0.0F, 0.0F, 0.0F)};
  levels.Add(black);
  EXPECT_EQ(levels.Measured().max_content_light_level, 0);
  EXPECT_EQ(levels.Measured().max_frame_average_light_level, 0);
}

}  // namespace
}  // namespace umbra::movie
