// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the signal of an HDR10 movie, include/umbra/movie/hdr10.h:
// - The PQ decode is right when it returns 0, 100, 1000 and 10000 cd/m² for
//   the signals SMPTE ST 2084's curve gives those luminances. umbra never
//   encodes PQ itself. OpenColorIO's view does.
// - The Y′CbCr conversion is right when black, white and the BT.2020
//   primaries land on the codes of BT.2100's limited range. The codes are
//   worked out by hand from K_R and K_B. The conversion clamps signals
//   outside the range. A 2 × 2 block shares the mean of its color
//   differences.
// - The light levels are right when MaxCLL is the brightest component of any
//   pixel, and MaxFALL the brightest picture's mean. The tests measure
//   pictures whose light is known.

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

// A pixel of R′G′B′ signal.
using Rgb = std::array<float, 3>;

// The PQ signals of 100 and 1000 cd/m² on SMPTE ST 2084's curve, to six
// places.
constexpr float kPq100 = 0.508078F;
constexpr float kPq1000 = 0.751827F;

// PqDecode returns the luminance that SMPTE ST 2084 gives a signal. The
// signals of 100 and 1000 cd/m², and the ends 0 and 1, decode to their
// luminance.
TEST(PqTest, DecodesKnownSignals) {
  constexpr base::quantity::Nits<float> kNit(1.0F);
  EXPECT_NEAR(PqDecode(kPq100) / kNit, 100.0F, 0.01F);
  EXPECT_NEAR(PqDecode(kPq1000) / kNit, 1000.0F, 0.1F);
  EXPECT_NEAR(PqDecode(1.0F) / kNit, 10000.0F, 0.5F);
  EXPECT_NEAR(PqDecode(0.0F) / kNit, 0.0F, 1e-6F);
}

// The codes of a 2 × 2 picture of one color.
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

// Black and white sit at the ends of Y′'s limited range, with neutral
// chroma. Black codes as Y′ 64 and white as Y′ 940, both with Cb and Cr at
// 512.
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

// The conversion uses BT.2020's matrix. Pure red and pure blue land on the
// codes worked out by hand:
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

// The conversion clamps signals to [0, 1] and takes a NaN as 0. A signal of
// 2 codes as white, a signal of −1 as black, and a NaN red as black.
TEST(YCbCrTest, ClampsSignalsOutsideTheRangeAndNotANumber) {
  EXPECT_EQ(CodesOf({2.0F, 2.0F, 2.0F}).y, 940);
  EXPECT_EQ(CodesOf({-1.0F, -1.0F, -1.0F}).y, 64);
  const Codes nan =
      CodesOf({std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F});
  EXPECT_EQ(nan.y, 64);
  EXPECT_EQ(nan.cr, 512);
}

// A block's four pixels share the mean of their color differences, while
// Y′ stays per pixel. A block of two red and two blue pixels gives:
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

// Chroma has half the width and half the height of the picture. A 4 × 2
// picture has two blocks side by side, a white one and a red one.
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

// MaxCLL is the brightest component of any pixel, and MaxFALL the brightest
// picture's mean. A pixel of 1000 cd/m² red beside one of 100 cd/m² gray
// gives MaxCLL 1000 and a mean of 550. A later picture of 100 cd/m² leaves
// both levels as they are.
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

// The light levels are 0 when no picture is added, and stay 0 after a black
// picture.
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
