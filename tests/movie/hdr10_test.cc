// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the numbers that a movie stores, and of how its light is measured,
// include/umbra/movie/hdr10.h:
// - PqDecode is right when it gives 0, 100, 1000 and 10000 cd/m² for the
//   signals that stand for them on the curve of SMPTE ST 2084. No test encodes
//   light and decodes it again, since umbra itself never encodes PQ.
//   OpenColorIO's view does.
// - ToYCbCr420 is right when black, white, red and blue get the codes that
//   BT.2100 gives them. The codes are worked out by hand from the weights of
//   red and blue, K_R = 0.2627 and K_B = 0.0593. Signals outside [0, 1] are
//   brought into it. Each block of 2 × 2 pixels keeps the mean of its Cb and
//   the mean of its Cr.
// - LightLevels is right when MaxCLL is the light of the brightest pixel, and
//   MaxFALL the mean light of the brightest picture. The tests measure pictures
//   whose light is known.

#include "umbra/movie/hdr10.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::movie {
namespace {

// The R′, G′ and B′ of a pixel: signals, encoded with PQ.
using Rgb = std::array<float, 3>;

// The signals that stand for 100 and for 1000 cd/m² on the curve PQ (SMPTE ST
// 2084), to six decimal places.
constexpr float kPq100 = 0.508078F;
constexpr float kPq1000 = 0.751827F;

// PqDecode gives the light that a signal stands for. The signals of 100 and
// 1000 cd/m² give 100 and 1000. The ends of the curve, 0 and 1, give 0 and
// 10000.
TEST(PqTest, DecodesKnownSignals) {
  constexpr base::quantity::Nits<float> kNit(1.0F);
  EXPECT_NEAR(PqDecode(kPq100) / kNit, 100.0F, 0.01F);
  EXPECT_NEAR(PqDecode(kPq1000) / kNit, 1000.0F, 0.1F);
  EXPECT_NEAR(PqDecode(1.0F) / kNit, 10000.0F, 0.5F);
  EXPECT_NEAR(PqDecode(0.0F) / kNit, 0.0F, 1e-6F);
}

// The codes of a picture of 2 × 2 pixels of one color. Its four Y′ are the
// same, and it has one Cb and one Cr.
struct Codes {
  // The Y′ code of every pixel.
  std::uint16_t y;
  // The block's Cb code.
  std::uint16_t cb;
  // The block's Cr code.
  std::uint16_t cr;
};

// The codes of a 2 × 2 picture whose every pixel is `signal`.
Codes CodesOf(const Rgb& signal) {
  const std::array<Rgb, 4> picture{signal, signal, signal, signal};
  YCbCrPicture planes;
  ToYCbCr420(picture, {2, 2}, planes);
  EXPECT_EQ(planes.y.size(), 4U);
  EXPECT_EQ(planes.cb.size(), 1U);
  EXPECT_EQ(planes.cr.size(), 1U);
  return {.y = planes.y.at(0), .cb = planes.cb.at(0), .cr = planes.cr.at(0)};
}

// Black and white have the least and the greatest code of Y′, and no color.
// Black has the Y′ 64 and white 940. Both have a Cb and a Cr of 512, which
// stands for 0.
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

// The conversion uses the weights of BT.2020. Pure red and pure blue get the
// codes worked out by hand. Each code is the result, rounded:
//
//   red   Y′ = 0.2627    876 · 0.2627 + 64 = 294.1
//         Cr = 0.5       the top of its range, 960
//         Cb = −0.2627 / (2 · 0.9407) = −0.13963
//                        896 · Cb + 512 = 386.9
//   blue  Y′ = 0.0593    115.9
//         Cb = 0.5       960
//         Cr = −0.0593 / (2 · 0.7373) = −0.040214
//                        476.0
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

// A signal above 1 counts as 1, one below 0 as 0, and a NaN, which is not a
// number, as 0. A pixel of three 2s gets the code of white, and one of three
// −1s that of black. A pixel whose red is a NaN, and the rest 0, is black too.
TEST(YCbCrTest, ClampsSignalsOutsideTheRangeAndNotANumber) {
  EXPECT_EQ(CodesOf({2.0F, 2.0F, 2.0F}).y, 940);
  EXPECT_EQ(CodesOf({-1.0F, -1.0F, -1.0F}).y, 64);
  const Codes nan =
      CodesOf({std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F});
  EXPECT_EQ(nan.y, 64);
  EXPECT_EQ(nan.cr, 512);
}

// Each pixel keeps its own Y′, and the four pixels of a block share the mean of
// their Cb and the mean of their Cr. A block of two red and two blue pixels
// gives:
//
//   Cb = (2 · −0.13963 + 2 · 0.5) / 4 = 0.18019    code 673.4
//   Cr = (2 · 0.5 + 2 · −0.040214) / 4 = 0.22989   code 718.0
TEST(YCbCrTest, AveragesTheColorDifferencesOfEachBlock) {
  const Rgb red{1.0F, 0.0F, 0.0F};
  const Rgb blue{0.0F, 0.0F, 1.0F};
  const std::array<Rgb, 4> picture{red, blue, blue, red};
  YCbCrPicture planes;
  ToYCbCr420(picture, {2, 2}, planes);
  EXPECT_EQ(planes.y, (std::vector<std::uint16_t>{294, 116, 116, 294}));
  EXPECT_EQ(planes.cb, (std::vector<std::uint16_t>{673}));
  EXPECT_EQ(planes.cr, (std::vector<std::uint16_t>{718}));
}

// Cb and Cr have half the width and half the height of the picture. A picture
// of 4 × 2 pixels has two blocks side by side, here a white one and a red one.
// So it has 8 numbers Y′, 2 Cb and 2 Cr.
TEST(YCbCrTest, SubsamplesChromaToHalfTheWidthAndHeight) {
  const Rgb white{1.0F, 1.0F, 1.0F};
  const Rgb red{1.0F, 0.0F, 0.0F};
  const std::array<Rgb, 8> picture{
      white, white, red, red, white, white, red, red,
  };
  YCbCrPicture planes;
  ToYCbCr420(picture, {4, 2}, planes);
  EXPECT_EQ(planes.y.size(), 8U);
  EXPECT_EQ(planes.cb, (std::vector<std::uint16_t>{512, 387}));
  EXPECT_EQ(planes.cr, (std::vector<std::uint16_t>{512, 960}));
}

// MaxCLL is the light of the brightest pixel, and MaxFALL the mean light of the
// brightest picture. The first picture has two pixels. The red of one is
// 1000 cd/m², and all three numbers of the other are 100 cd/m², so the mean is
// 550. The second picture is 100 cd/m² everywhere. It comes later, and is less
// bright, so MaxCLL stays 1000 and MaxFALL 550.
TEST(LightLevelsTest, MeasuresTheBrightestPixelAndPictureAverage) {
  LightLevels levels;
  const std::array<Rgb, 2> first{
      Rgb{kPq1000, 0.0F, 0.0F},
      Rgb{kPq100, kPq100, kPq100},
  };
  levels.Add(first);
  const std::array<Rgb, 2> second{
      Rgb{kPq100, kPq100, kPq100},
      Rgb{kPq100, kPq100, kPq100},
  };
  levels.Add(second);
  const base::bridge::ffmpeg::ContentLightLevel measured = levels.Measured();
  EXPECT_EQ(measured.max_content_light_level,
            base::quantity::Nits<std::uint16_t>(1000));
  EXPECT_EQ(measured.max_frame_average_light_level,
            base::quantity::Nits<std::uint16_t>(550));
}

// Both light levels are 0 after a black picture. MaxCLL is 0 before any picture
// too.
TEST(LightLevelsTest, IsZeroForBlackOrNoPictures) {
  LightLevels levels;
  EXPECT_EQ(levels.Measured().max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
  const std::array<Rgb, 1> black{Rgb{0.0F, 0.0F, 0.0F}};
  levels.Add(black);
  EXPECT_EQ(levels.Measured().max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
  EXPECT_EQ(levels.Measured().max_frame_average_light_level,
            base::quantity::Nits<std::uint16_t>());
}

}  // namespace
}  // namespace umbra::movie
