// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the film's layout (see include/umbra/device/film_layout.h): its
// planes, the indexing of its pixels and the running mean its pixels hold.
//
// The layout is right when the count plane, one float per pixel, starts
// the film, every var's plane starts where the one before ends and takes
// w·h·c floats with its var's fold kind, and when a pixel's index counts
// row by row from the data window's top left, overscan included: then a
// plane and its render buffer hold a pixel at the same index. No layout is
// made for a var of ranked entries, which nothing folds yet, nor for more
// samples than a count holds. The running mean is right when it is the mean
// of every sample taken in, whether they come in one batch or in several.

#include "umbra/device/film_layout.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "umbra/device/frame_parameters.h"
#include "umbra/device/image.h"

namespace umbra::device {
namespace {

// An infinite mean, as a depth is once any sample's ray meets nothing.
constexpr float kInfinite = std::numeric_limits<float>::infinity();

// A var of `source` and `channels`, with no render buffer.
FilmVar VarOf(VarSource source, std::uint32_t channels) {
  return {.source = source, .pixels = {}, .channels = channels};
}

// The frame of a product over `window`, with `vars`.
FrameParameters FrameOf(const PixelWindow& window,
                        std::span<const FilmVar> vars) {
  FrameParameters frame;
  frame.image.window = window;
  frame.vars = vars;
  return frame;
}

// The film's layout for `frame`, which fails the test when there is none.
FilmLayout Planned(const FrameParameters& frame) {
  const std::optional<FilmLayout> layout = PlanFilm(frame);
  if (!layout.has_value()) {
    ADD_FAILURE() << "no layout for " << frame.vars.size() << " vars";
    return {};
  }
  return *layout;
}

// The count plane starts the film, and each plane starts where the one
// before ends: 4×3 pixels of 4, 1 and 3 channels give offsets 12, 60 and
// 72, and 108 floats in all.
TEST(PlanFilmTest, LaysThePlanesOutOneAfterAnother) {
  const std::array vars = {
      VarOf(VarSource::kColor, 4),
      VarOf(VarSource::kDepth, 1),
      VarOf(VarSource::kNormal, 3),
  };
  // 4×3 pixels, overscanning the image on its left and top.
  const FilmLayout layout = Planned(
      FrameOf({.x_min = -1, .y_min = -1, .x_end = 3, .y_end = 2}, vars));
  ASSERT_EQ(layout.Planes().size(), 3U);
  EXPECT_EQ(layout.pixels, 12U);
  EXPECT_EQ(FilmLayout::CountPlane().offset, 0U);
  EXPECT_EQ(layout.storage.at(0).offset, 12U);
  EXPECT_EQ(layout.storage.at(1).offset, 60U);
  EXPECT_EQ(layout.storage.at(2).offset, 72U);
  EXPECT_EQ(layout.floats, 108U);
  for (std::size_t index = 0; index < vars.size(); ++index) {
    EXPECT_EQ(layout.storage.at(index).source, vars.at(index).source);
    EXPECT_EQ(layout.storage.at(index).channels, vars.at(index).channels);
    EXPECT_EQ(layout.storage.at(index).fold, FoldKind::kMean);
  }
}

// A var of ranked entries has no fold yet (#574): no film holds one, so
// that no fold meets a plane it cannot fold.
TEST(PlanFilmTest, RefusesAVarOfRankedEntries) {
  std::array vars = {VarOf(VarSource::kColor, 4), VarOf(VarSource::kDepth, 1)};
  vars.at(1).fold = FoldKind::kRankedEntries;
  EXPECT_FALSE(PlanFilm(FrameOf({.x_end = 2, .y_end = 2}, vars)).has_value());
}

// A count is a float32: exact up to 2²⁴ samples, so a product of more has
// no film.
TEST(PlanFilmTest, CountsAtMostTheSamplesAFloatHoldsExactly) {
  const std::array vars = {VarOf(VarSource::kColor, 4)};
  FrameParameters frame = FrameOf({.x_end = 2, .y_end = 2}, vars);
  frame.samples_per_pixel = static_cast<std::uint32_t>(kMostSamplesCounted);
  EXPECT_TRUE(PlanFilm(frame).has_value());
  frame.samples_per_pixel += 1;
  EXPECT_FALSE(PlanFilm(frame).has_value());
  EXPECT_EQ(SamplesOf(static_cast<float>(kMostSamplesCounted)),
            kMostSamplesCounted);
  EXPECT_EQ(SamplesOf(1e30F), kMostSamplesCounted);
  EXPECT_EQ(SamplesOf(-3.0F), 0U);
  EXPECT_EQ(SamplesOf(std::nanf("")), 0U);
}

TEST(PlanFilmTest, TakesNoFloatsForAnEmptyWindow) {
  const std::array vars = {VarOf(VarSource::kColor, 4)};
  const FilmLayout layout =
      Planned(FrameOf({.x_min = 2, .y_min = 2, .x_end = 1, .y_end = 4}, vars));
  EXPECT_EQ(layout.Planes().size(), 1U);
  EXPECT_EQ(layout.pixels, 0U);
  EXPECT_EQ(layout.floats, 0U);
}

TEST(PlanFilmTest, HoldsAtMostItsCapacityOfPlanes) {
  const PixelWindow window{.x_end = 2, .y_end = 2};
  const std::vector<FilmVar> full(kMaxFilmPlanes);
  const FilmLayout layout = Planned(FrameOf(window, full));
  EXPECT_EQ(layout.Planes().size(), kMaxFilmPlanes);
  const std::vector<FilmVar> beyond(kMaxFilmPlanes + 1);
  EXPECT_FALSE(PlanFilm(FrameOf(window, beyond)).has_value());
}

// An 8-wide window whose top left is (−2, −1): its first pixel is 0, the
// end of its first row 7, and the start of its second 8.
TEST(PixelIndexTest, CountsRowByRowFromTheWindowsTopLeft) {
  const PixelWindow window{.x_min = -2, .y_min = -1, .x_end = 6, .y_end = 5};
  EXPECT_EQ(PixelIndex(window, -2, -1), 0U);
  EXPECT_EQ(PixelIndex(window, 5, -1), 7U);
  EXPECT_EQ(PixelIndex(window, -2, 0), 8U);
  EXPECT_EQ(PixelIndex(window, 5, 4), 47U);
}

// With n = 0 the mean is the batch's, whatever the film held before, even
// an infinite depth or a NaN left by another product.
TEST(UpdateMeanTest, IsTheBatchsMeanOverNoSample) {
  const PassCounts first{.before = 0, .batch = 4};
  EXPECT_EQ(UpdateMean(-7.0F, 0.25F, first), 0.25F);
  EXPECT_EQ(UpdateMean(kInfinite, 0.25F, first), 0.25F);
  EXPECT_EQ(UpdateMean(std::nanf(""), 0.25F, first), 0.25F);
}

// A batch of m samples counts m / (n + m): 1 sample of mean 4 and 3 of
// mean 0 average to 1, and 3 of mean 4 with 1 of mean 0 to 3.
TEST(UpdateMeanTest, WeighsTheBatchByItsSamples) {
  EXPECT_EQ(UpdateMean(4.0F, 0.0F, {.before = 1, .batch = 3}), 1.0F);
  EXPECT_EQ(UpdateMean(4.0F, 0.0F, {.before = 3, .batch = 1}), 3.0F);
  EXPECT_EQ(UpdateMean(2.0F, 6.0F, {.before = 2, .batch = 2}), 4.0F);
}

TEST(UpdateMeanTest, KeepsTheMeanForAnEmptyBatch) {
  EXPECT_EQ(UpdateMean(2.0F, 9.0F, {.before = 5, .batch = 0}), 2.0F);
}

// A constant stays exactly constant, as an alpha of 1 must.
TEST(UpdateMeanTest, KeepsAConstantExact) {
  float mean = 1.0F;
  for (std::uint64_t before = 1; before < 100; before += 3) {
    mean = UpdateMean(mean, 1.0F, {.before = before, .batch = 3});
  }
  EXPECT_EQ(mean, 1.0F);
}

// The mean of samples one of which is infinite is infinite: a depth is
// infinite once any ray misses, whichever batch missed.
TEST(UpdateMeanTest, StaysInfiniteOnceASampleIs) {
  EXPECT_EQ(UpdateMean(kInfinite, 2.0F, {.before = 4, .batch = 4}), kInfinite);
  EXPECT_EQ(UpdateMean(2.0F, kInfinite, {.before = 4, .batch = 4}), kInfinite);
  EXPECT_EQ(UpdateMean(kInfinite, kInfinite, {.before = 4, .batch = 4}),
            kInfinite);
}

}  // namespace
}  // namespace umbra::device
