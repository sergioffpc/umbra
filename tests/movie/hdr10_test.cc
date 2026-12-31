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
//   brought into it. Each block of 2 × 2 pixels has one Cb and one Cr, filtered
//   around its top left pixel. The tests put an edge between red and blue at
//   several places, and work out by hand how much of each color a block gets.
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

// The brightest red and the brightest blue of BT.2020.
constexpr Rgb kRed{1.0F, 0.0F, 0.0F};
constexpr Rgb kBlue{0.0F, 0.0F, 1.0F};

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
  const Codes red = CodesOf(kRed);
  EXPECT_EQ(red.y, 294);
  EXPECT_EQ(red.cb, 387);
  EXPECT_EQ(red.cr, 960);
  const Codes blue = CodesOf(kBlue);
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

// Each pixel keeps its own Y′, whatever the colors around it. Red has the code
// 294, and blue 116.
TEST(YCbCrTest, KeepsTheBrightnessOfEachPixel) {
  const std::array<Rgb, 4> picture{kRed, kBlue, kBlue, kRed};
  YCbCrPicture planes;
  ToYCbCr420(picture, {2, 2}, planes);
  EXPECT_EQ(planes.y, (std::vector<std::uint16_t>{294, 116, 116, 294}));
}

// Cb and Cr have half the width and half the height of the picture. A picture
// of 4 × 2 pixels has two blocks side by side. So it has 8 numbers Y′, 2 Cb and
// 2 Cr.
TEST(YCbCrTest, SubsamplesChromaToHalfTheWidthAndHeight) {
  const std::array<Rgb, 8> picture{};
  YCbCrPicture planes;
  ToYCbCr420(picture, {4, 2}, planes);
  EXPECT_EQ(planes.y.size(), 8U);
  EXPECT_EQ(planes.cb.size(), 2U);
  EXPECT_EQ(planes.cr.size(), 2U);
}

// The planes of a picture of `size` whose pixels are blue from the column
// `first_blue.at(0)` and the row `first_blue.at(1)` on, and red elsewhere.
YCbCrPicture BlueFrom(std::array<std::int32_t, 2> first_blue,
                      std::array<std::int32_t, 2> size) {
  std::vector<Rgb> picture;
  for (std::int32_t row = 0; row < size.at(1); ++row) {
    for (std::int32_t column = 0; column < size.at(0); ++column) {
      picture.push_back(
          column >= first_blue.at(0) && row >= first_blue.at(1) ? kBlue : kRed);
    }
  }
  YCbCrPicture planes;
  ToYCbCr420(picture, size, planes);
  return planes;
}

// The codes of the blocks along an edge between red and blue.
struct EdgeCodes {
  // The first blue column of a vertical edge, or the first blue row of a
  // horizontal one.
  std::int32_t first_blue;
  // The Cb codes of the four blocks across the edge.
  std::vector<std::uint16_t> cb;
  // Their Cr codes.
  std::vector<std::uint16_t> cr;
};

// The codes of a picture 8 pixels across an edge. The four blocks have their
// top left pixels at 0, 2, 4 and 6, and each block takes 1/4, 2/4 and 1/4 of
// the pixels before, at and after that place:
//
//   first blue    pixels           what the blocks mix
//   0             B B B B B B B B  blue everywhere
//   1             R B B B B B B B  block 0: R R B. The pixel before the border
//                                  is the border's own, red.
//   2             R R B B B B B B  block 1: R B B
//   3             R R R B B B B B  block 1: R R B
//   7             R R R R R R R B  block 3: R R B
//
// With the Cb and the Cr of red and blue worked out above, the codes are:
//
//   R R B    Cb = 3/4 · −0.13963 + 1/4 · 0.5 = 0.02028        530.2
//            Cr = 3/4 · 0.5 + 1/4 · −0.040214 = 0.36495       839.0
//   R B B    Cb = 1/4 · −0.13963 + 3/4 · 0.5 = 0.34009        816.7
//            Cr = 1/4 · 0.5 + 3/4 · −0.040214 = 0.09484       597.0
std::vector<EdgeCodes> EdgesOfRedAndBlue() {
  return {
      {.first_blue = 0, .cb = {960, 960, 960, 960}, .cr = {476, 476, 476, 476}},
      {.first_blue = 1, .cb = {530, 960, 960, 960}, .cr = {839, 476, 476, 476}},
      {.first_blue = 2, .cb = {387, 817, 960, 960}, .cr = {960, 597, 476, 476}},
      {.first_blue = 3, .cb = {387, 530, 960, 960}, .cr = {960, 839, 476, 476}},
      {.first_blue = 7, .cb = {387, 387, 387, 530}, .cr = {960, 960, 960, 839}},
  };
}

// The color of a block is filtered around the column of its top left pixel. The
// picture is 8 × 2, red on the left and blue on the right.
TEST(YCbCrTest, FiltersAVerticalEdgeAroundTheTopLeftPixel) {
  for (const EdgeCodes& edge : EdgesOfRedAndBlue()) {
    const YCbCrPicture planes = BlueFrom({edge.first_blue, 0}, {8, 2});
    EXPECT_EQ(planes.cb, edge.cb) << "blue from column " << edge.first_blue;
    EXPECT_EQ(planes.cr, edge.cr) << "blue from column " << edge.first_blue;
  }
}

// The color of a block is filtered around the row of its top left pixel, with
// the same weights as across the columns. The picture is 2 × 8, red at the top
// and blue at the bottom.
TEST(YCbCrTest, FiltersAHorizontalEdgeAroundTheTopLeftPixel) {
  for (const EdgeCodes& edge : EdgesOfRedAndBlue()) {
    const YCbCrPicture planes = BlueFrom({0, edge.first_blue}, {2, 8});
    EXPECT_EQ(planes.cb, edge.cb) << "blue from row " << edge.first_blue;
    EXPECT_EQ(planes.cr, edge.cr) << "blue from row " << edge.first_blue;
  }
}

// At a corner, the weight of a pixel is the product of its weight across the
// columns and its weight across the rows. The picture is 4 × 4, blue from a
// place (n, n) to the bottom right corner, and red elsewhere. Each case gives
// the share of blue in the four blocks, and the Cb that it makes:
//
//   n = 1    1/16   1/4        422.7   530.2
//            1/4    1          530.2   960
//   n = 2    0      0          386.9   386.9
//            0      9/16       386.9   709.3
//   n = 3    0      0          386.9   386.9
//            0      1/16       386.9   422.7
TEST(YCbCrTest, FiltersACornerInBothDirections) {
  EXPECT_EQ(BlueFrom({1, 1}, {4, 4}).cb,
            (std::vector<std::uint16_t>{423, 530, 530, 960}));
  EXPECT_EQ(BlueFrom({2, 2}, {4, 4}).cb,
            (std::vector<std::uint16_t>{387, 387, 387, 709}));
  EXPECT_EQ(BlueFrom({3, 3}, {4, 4}).cb,
            (std::vector<std::uint16_t>{387, 387, 387, 423}));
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
