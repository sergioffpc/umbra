// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the comparison of a render with its reference
// (reference_image.h), on small images made in memory: the per-pixel rule
// |r − e| ≤ a + ρ·|e| holds at its bound and fails just past it, in any
// channel; two images of other channels, resolutions or data windows are
// not compared pixel by pixel and say why; and a reference written twice is
// the same bytes, so that rewriting the references of an unchanged commit
// changes no file.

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

// A tolerance of round numbers, so that its bound is exact in the tests.
constexpr Tolerance kTolerance{.absolute = 0.25F, .relative = 0.5F};

// A 2×2 image of channels color.R and color.G, its data window the whole
// display window, its values 1 to 8.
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

// The bytes of the file at `path`.
std::string BytesOf(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

TEST(CompareTest, TheSameImagePassesWithNoDifference) {
  const Verdict verdict = Compare(TwoByTwo(), TwoByTwo(), kTolerance);
  EXPECT_TRUE(verdict.Passed());
  EXPECT_EQ(verdict.pixels, 4U);
  EXPECT_EQ(verdict.differing_pixels, 0U);
  EXPECT_EQ(verdict.greatest_error, 0.0);
}

// The bound of a value e is a + ρ·|e|: at it the pixel passes, but differs.
TEST(CompareTest, AValueAtItsBoundPasses) {
  Image rendered = TwoByTwo();
  // e = 4, at pixel (1, 0), channel G: the bound is 0.25 + 0.5 · 4 = 2.25.
  rendered.pixels[3] = 4.0F + 2.25F;
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_TRUE(verdict.Passed()) << Describe(verdict);
  EXPECT_EQ(verdict.differing_pixels, 1U);
  EXPECT_EQ(verdict.greatest_error, 2.25);
}

// Past the bound the pixel fails, and the verdict says where its greatest
// error is.
TEST(CompareTest, AValuePastItsBoundFailsTheRender) {
  Image rendered = TwoByTwo();
  // e = 7, at pixel (1, 1), channel R: the bound is 3.75.
  rendered.pixels[6] = 7.0F - 4.0F;
  // e = 1, at pixel (0, 0): within its bound of 0.75.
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

// Near zero the absolute tolerance alone bounds a value.
TEST(CompareTest, AValueNearZeroIsBoundByTheAbsoluteTolerance) {
  Image reference = TwoByTwo();
  reference.pixels[1] = 0.0F;
  Image rendered = reference;
  rendered.pixels[1] = 0.3F;
  EXPECT_EQ(Compare(rendered, reference, kTolerance).failing_pixels, 1U);
  rendered.pixels[1] = -0.25F;
  EXPECT_TRUE(Compare(rendered, reference, kTolerance).Passed());
}

// A NaN where the reference has a number fails, with an infinite error; a
// NaN where the reference has one too is no difference.
TEST(CompareTest, ANaNFailsUnlessTheReferenceHasOne) {
  Image rendered = TwoByTwo();
  rendered.pixels[2] = std::numeric_limits<float>::quiet_NaN();
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_EQ(verdict.failing_pixels, 1U);
  EXPECT_TRUE(std::isinf(verdict.greatest_error));
  EXPECT_TRUE(Compare(rendered, rendered, kTolerance).Passed());
}

// The channels are matched by name, whatever order each file keeps them in.
TEST(CompareTest, ChannelsAreMatchedByName) {
  Image rendered = TwoByTwo();
  rendered.channels = {"color.G", "color.R"};
  rendered.pixels = {2, 1, 4, 3, 6, 5, 8, 7};
  EXPECT_TRUE(Compare(rendered, TwoByTwo(), kTolerance).Passed());
}

TEST(CompareTest, AMissingChannelFailsAndIsNamed) {
  Image rendered = TwoByTwo();
  rendered.channels = {"color.R"};
  rendered.pixels = {1, 3, 5, 7};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render lacks the reference's channel color.G");
}

TEST(CompareTest, AnExtraChannelFailsAndIsNamed) {
  Image rendered = TwoByTwo();
  rendered.channels.emplace_back("color.B");
  rendered.pixels = {1, 2, 0, 3, 4, 0, 5, 6, 0, 7, 8, 0};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render has a channel the reference lacks, color.B");
}

TEST(CompareTest, AnotherResolutionFailsAndSaysBoth) {
  Image rendered = TwoByTwo();
  rendered.resolution = {4, 2};
  const Verdict verdict = Compare(rendered, TwoByTwo(), kTolerance);
  EXPECT_FALSE(verdict.Passed());
  EXPECT_EQ(Describe(verdict),
            "the render's resolution is 4×2, the reference's 2×2");
}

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

// The difference holds |r − e| in the reference's channels, in floats.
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

  // Holds the files a test writes, removed after it.
  std::filesystem::path directory_;
};

// A reference reads back as it was written: its windows, channels, formats
// and values, a data window smaller than the display window included.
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

// The same image written twice, a second apart, gives the same bytes: no
// date or other attribute of the moment is written.
TEST_F(WriteImageTest, TheSameImageWritesTheSameBytes) {
  const std::filesystem::path first = directory_ / "first.exr";
  const std::filesystem::path second = directory_ / "second.exr";
  ASSERT_TRUE(WriteImage(TwoByTwo(), first).has_value());
  sleep(1);
  ASSERT_TRUE(WriteImage(TwoByTwo(), second).has_value());
  EXPECT_EQ(BytesOf(first), BytesOf(second));
}

TEST_F(WriteImageTest, AFileThatIsNotThereFailsToRead) {
  EXPECT_FALSE(ReadImage(directory_ / "none.exr").has_value());
}

}  // namespace
}  // namespace umbra::references
