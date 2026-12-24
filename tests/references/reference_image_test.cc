// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a render is compared with its reference image
// (reference_image.h), on small images made in memory. The reference tests are
// only as good as this comparison: one that passed everything would never find
// a change. The tests check three things:
//
// 1. A value that differs by exactly what the tolerance allows passes, and one
//    that differs by more fails, in any channel.
// 2. Two images with other channels, resolutions or data windows are not
//    compared pixel by pixel. The verdict says why.
// 3. A reference image that is written twice gives the same bytes. So writing
//    the reference images again, with nothing changed, changes no file.

#include "reference_image.h"

#include <OpenImageIO/typedesc.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace umbra::references {
namespace {

// A tolerance of numbers that a float holds exactly, so that each bound in the
// tests is exact: a value e may differ by up to 0.25 + 0.5·|e|.
constexpr Tolerance kTolerance{.absolute = 0.25F, .relative = 0.5F};

// Returns a 2 × 2 image of channels color.R and color.G. Its data window is
// the whole display window, and its values are 1 to 8.
Image TwoByTwo() {
  return Image{
      .resolution = {2, 2},
      .data_origin = {0, 0},
      .data_size = {2, 2},
      .channels = {"color.R", "color.G"},
      .formats = {OIIO::TypeHalf, OIIO::TypeFloat},
      .pixels = {1, 2, 3, 4, 5, 6, 7, 8},
  };
}

// Returns the bytes of the file at `path`.
std::string BytesOf(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

// An image compared with itself passes, and no pixel differs. The case is
// the 2 × 2 image against a copy of it.
TEST(CompareTest, TheSameImagePassesWithNoDifference) {
  const Verdict verdict = Compare(TwoByTwo(), TwoByTwo(), kTolerance);
  EXPECT_TRUE(verdict.Passed());
  EXPECT_EQ(verdict.pixels, 4U);
  EXPECT_EQ(verdict.differing_pixels, 0U);
  EXPECT_EQ(verdict.greatest_error, 0.0);
}

// A value that differs by exactly what the tolerance allows passes, though its
// pixel counts as differing. The case moves one value by exactly its bound.
TEST(CompareTest, AValueAtItsBoundPasses) {
  Image rendered = TwoByTwo();
  // The value e = 4 is at pixel (1, 0), channel G. Its bound is
  // 0.25 + 0.5 · 4 = 2.25.
  rendered.pixels[3] = 4.0F + 2.25F;
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_TRUE(verdict.Passed()) << Describe(verdict);
  EXPECT_EQ(verdict.differing_pixels, 1U);
  EXPECT_EQ(verdict.greatest_error, 2.25);
}

// A value past its bound fails the render, and the verdict says where the
// greatest error is. The case moves one value past its bound and another
// within it.
TEST(CompareTest, AValuePastItsBoundFailsTheRender) {
  Image rendered = TwoByTwo();
  // The value e = 7 is at pixel (1, 1), channel R. Its bound is 3.75.
  rendered.pixels[6] = 7.0F - 4.0F;
  // The value e = 1 is at pixel (0, 0). The move stays within its bound of
  // 0.75.
  rendered.pixels[0] = 1.5F;
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(verdict.failing_pixels, 1U);
  EXPECT_EQ(verdict.differing_pixels, 2U);
  EXPECT_EQ(verdict.greatest_error, 4.0);
  EXPECT_EQ(verdict.greatest_at, (std::array<int, 2>{1, 1}));
  EXPECT_EQ(verdict.greatest_channel, "color.R");
  EXPECT_EQ(Describe(verdict),
            "1 of 4 pixels beyond the tolerance; the greatest error, 4 in "
            "color.R, at pixel (1, 1); 2 pixels differ at all");
}

// Near zero, the absolute tolerance alone bounds a value. The case sets a
// reference value of 0. A move of 0.3 fails, and a move of 0.25 passes.
TEST(CompareTest, AValueNearZeroIsBoundByTheAbsoluteTolerance) {
  Image reference = TwoByTwo();
  reference.pixels[1] = 0.0F;
  Image rendered = reference;
  rendered.pixels[1] = 0.3F;
  EXPECT_EQ(Compare(rendered, reference, kTolerance).failing_pixels, 1U);
  rendered.pixels[1] = -0.25F;
  EXPECT_TRUE(Compare(rendered, reference, kTolerance).Passed());
}

// A NaN, the result of a computation that has no answer, fails unless the
// reference image has a NaN there too. A NaN against a number gives an infinite
// error. A NaN against a NaN is no difference.
TEST(CompareTest, ANaNFailsUnlessTheReferenceHasOne) {
  Image rendered = TwoByTwo();
  rendered.pixels[2] = std::numeric_limits<float>::quiet_NaN();
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_EQ(verdict.failing_pixels, 1U);
  EXPECT_TRUE(std::isinf(verdict.greatest_error));
  EXPECT_TRUE(Compare(rendered, rendered, kTolerance).Passed());
}

// Channels match by name, whatever order each image keeps them in. The case
// swaps the render's two channels, and their values with them.
TEST(CompareTest, ChannelsAreMatchedByName) {
  Image rendered = TwoByTwo();
  rendered.channels = {"color.G", "color.R"};
  rendered.pixels = {2, 1, 4, 3, 6, 5, 8, 7};
  EXPECT_TRUE(Compare(rendered, TwoByTwo(), kTolerance).Passed());
}

// A render that lacks a channel of the reference image fails, and the
// verdict names the channel. The case drops color.G.
TEST(CompareTest, AMissingChannelFailsAndIsNamed) {
  Image rendered = TwoByTwo();
  rendered.channels = {"color.R"};
  rendered.pixels = {1, 3, 5, 7};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render lacks the reference's channel color.G");
}

// A render with a channel the reference image lacks fails, and the verdict
// names the channel. The case adds color.B.
TEST(CompareTest, AnExtraChannelFailsAndIsNamed) {
  Image rendered = TwoByTwo();
  rendered.channels.emplace_back("color.B");
  rendered.pixels = {1, 2, 0, 3, 4, 0, 5, 6, 0, 7, 8, 0};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render has a channel the reference lacks, color.B");
}

// A render of another resolution fails, and the verdict gives both
// resolutions. The case widens the render to 4 × 2.
TEST(CompareTest, AnotherResolutionFailsAndSaysBoth) {
  Image rendered = TwoByTwo();
  rendered.resolution = {4, 2};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render's resolution is 4×2, the reference's 2×2");
}

// A render of another data window fails, and the verdict gives both data
// windows. The case keeps only the render's right column.
TEST(CompareTest, AnotherDataWindowFailsAndSaysBoth) {
  Image rendered = TwoByTwo();
  rendered.data_origin = {1, 0};
  rendered.data_size = {1, 2};
  rendered.pixels = {3, 4, 7, 8};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render's data window is 1×2 at (1, 0), the reference's 2×2 "
            "at (0, 0)");
}

// The difference image holds |r − e| of each value, as floats, in the
// reference image's channels. The case moves one value from 6 to 1.
TEST(DifferenceTest, HoldsTheAbsoluteErrorOfEachValue) {
  Image rendered = TwoByTwo();
  rendered.pixels[5] = 1.0F;
  const Image difference = Difference(rendered, TwoByTwo());
  EXPECT_EQ(difference.channels, TwoByTwo().channels);
  EXPECT_EQ(difference.formats,
            (std::vector<OIIO::TypeDesc>{OIIO::TypeFloat, OIIO::TypeFloat}));
  EXPECT_EQ(difference.pixels, (std::vector<float>{0, 0, 0, 0, 0, 5, 0, 0}));
}

class WriteImageTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 std::format("umbra-reference-image-{}", getpid());
    std::filesystem::create_directories(directory_);
  }
  void TearDown() override { std::filesystem::remove_all(directory_); }

  // The directory of the files a test writes. TearDown removes it.
  std::filesystem::path directory_;
};

// A reference image reads back as it is written: its windows, channels,
// formats and values. The case has a data window smaller than its display
// window.
TEST_F(WriteImageTest, AnImageReadsBackAsItWasWritten) {
  Image image = TwoByTwo();
  image.resolution = {4, 3};
  image.data_origin = {1, 1};
  const std::filesystem::path file = directory_ / "image.exr";
  ASSERT_TRUE(WriteImage(image, file).has_value());
  const auto read = ReadImage(file);
  ASSERT_TRUE(read.has_value()) << read.error();
  EXPECT_EQ(read->resolution, image.resolution);
  EXPECT_EQ(read->data_origin, image.data_origin);
  EXPECT_EQ(read->data_size, image.data_size);
  EXPECT_EQ(read->channels, image.channels);
  EXPECT_EQ(read->formats, image.formats);
  EXPECT_EQ(read->pixels, image.pixels);
}

// The same image always writes the same bytes, because no date or other
// attribute of the moment is written. The case writes one image twice, a
// second apart.
TEST_F(WriteImageTest, TheSameImageWritesTheSameBytes) {
  const std::filesystem::path first = directory_ / "first.exr";
  const std::filesystem::path second = directory_ / "second.exr";
  ASSERT_TRUE(WriteImage(TwoByTwo(), first).has_value());
  sleep(1);
  ASSERT_TRUE(WriteImage(TwoByTwo(), second).has_value());
  EXPECT_EQ(BytesOf(first), BytesOf(second));
}

// Reading a file that does not exist fails with an error. The case reads a
// missing file in the test's directory.
TEST_F(WriteImageTest, AFileThatIsNotThereFailsToRead) {
  EXPECT_FALSE(ReadImage(directory_ / "none.exr").has_value());
}

}  // namespace
}  // namespace umbra::references
