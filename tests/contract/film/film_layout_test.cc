// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the film's layout and of its running mean
// (include/umbra/contract/film/film_layout.h).
//
// A film is one array of floats, which several parts of umbra read. They find
// the same numbers only if the layout is right:
//
// - the count plane, one float per pixel, starts the film;
// - every var's plane starts where the one before ends, and takes w·h·c floats,
//   for w·h pixels of c channels;
// - a pixel's index counts row by row from the data window's top left, even
//   where the window starts at negative coordinates.
//
// The same planes laid out over fewer pixels, as a film of zones holds them,
// keep their order, their channels and their folds.
//
// No layout is made for a product that a film cannot hold: too many vars, a var
// of ranked entries, or more samples than a count holds.
//
// The running mean is right when it equals the mean of every sample taken in,
// whether the samples come in one batch or in several.

#include "umbra/contract/film/film_layout.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::film {
namespace {

// An infinite mean, as a depth is once any sample's ray meets nothing.
constexpr float kInfinite = std::numeric_limits<float>::infinity();

// A var of `source` and `channels`, with no render buffer.
product::FilmVar VarOf(product::VarSource source, std::uint32_t channels) {
  return {.source = source,
          .pixels = {},
          .channels = base::quantity::ChannelCount(channels)};
}

// The frame of a product over `window`, with `vars`.
product::FrameParameters FrameOf(const product::PixelWindow& window,
                                 std::span<const product::FilmVar> vars) {
  product::FrameParameters frame;
  frame.image.window = window;
  frame.vars = vars;
  return frame;
}

// The counts of an update: `before` samples in the mean, `batch` more.
PassCounts Counts(std::uint32_t before, std::uint32_t batch) {
  return {.before = base::quantity::SampleCount(before),
          .batch = base::quantity::SampleCount(batch)};
}

// The film's layout for `frame`. It fails the test when there is none.
FilmLayout Planned(const product::FrameParameters& frame) {
  const std::optional<FilmLayout> layout = PlanFilm(frame);
  if (!layout.has_value()) {
    ADD_FAILURE() << "no layout for " << frame.vars.size() << " vars";
    return {};
  }
  return *layout;
}

// The count plane starts the film, and each plane starts where the one
// before ends. 4×3 pixels with planes of 4, 1 and 3 channels give offsets
// 12, 60 and 72, and 108 floats in all.
TEST(PlanFilmTest, LaysThePlanesOutOneAfterAnother) {
  const std::array vars = {
      VarOf(product::VarSource::kColor, 4),
      VarOf(product::VarSource::kDepth, 1),
      VarOf(product::VarSource::kNormal, 3),
  };
  // 4×3 pixels, overscanning the image on its left and top.
  const FilmLayout layout =
      Planned(FrameOf({.first = {-1, -1}, .end = {3, 2}}, vars));
  ASSERT_EQ(layout.Planes().size(), 3U);
  EXPECT_EQ(layout.pixels.Value(), 12U);
  EXPECT_EQ(FilmLayout::CountPlane().offset.Value(), 0U);
  EXPECT_EQ(layout.storage.at(0).offset.Value(), 12U);
  EXPECT_EQ(layout.storage.at(1).offset.Value(), 60U);
  EXPECT_EQ(layout.storage.at(2).offset.Value(), 72U);
  EXPECT_EQ(layout.floats.Value(), 108U);
  for (std::size_t index = 0; index < vars.size(); ++index) {
    EXPECT_EQ(layout.storage.at(index).source, vars.at(index).source);
    EXPECT_EQ(layout.storage.at(index).channels, vars.at(index).channels);
    EXPECT_EQ(layout.storage.at(index).fold, product::FoldKind::kMean);
  }
}

// A layout over other pixels keeps its planes, and lays them out again one
// after another. The planes of 4×3 pixels, over 5 pixels, start at 5, 25 and
// 30, and take 45 floats. Over no pixel they take none.
TEST(LayoutOverTest, LaysTheSamePlanesOutOverOtherPixels) {
  const std::array vars = {
      VarOf(product::VarSource::kColor, 4),
      VarOf(product::VarSource::kDepth, 1),
      VarOf(product::VarSource::kNormal, 3),
  };
  const FilmLayout whole =
      Planned(FrameOf({.first = {-1, -1}, .end = {3, 2}}, vars));
  const FilmLayout over = LayoutOver(whole, base::quantity::PixelCount(5));
  ASSERT_EQ(over.Planes().size(), 3U);
  EXPECT_EQ(over.pixels.Value(), 5U);
  EXPECT_EQ(over.storage.at(0).offset.Value(), 5U);
  EXPECT_EQ(over.storage.at(1).offset.Value(), 25U);
  EXPECT_EQ(over.storage.at(2).offset.Value(), 30U);
  EXPECT_EQ(over.floats.Value(), 45U);
  for (std::size_t index = 0; index < vars.size(); ++index) {
    EXPECT_EQ(over.storage.at(index).source, vars.at(index).source);
    EXPECT_EQ(over.storage.at(index).channels, vars.at(index).channels);
    EXPECT_EQ(over.storage.at(index).fold, whole.storage.at(index).fold);
  }
  EXPECT_EQ(LayoutOver(whole, whole.pixels).floats, whole.floats);
  EXPECT_EQ(LayoutOver(whole, base::quantity::PixelCount()).floats.Value(), 0U);
}

// A layout has a plane of a source when one of its vars is of that source.
// A product of a color and a normal has no plane of the guiding direction,
// and one of the normal.
TEST(HasPlaneOfTest, FindsTheSourceOfAnyOfItsVars) {
  const std::array vars = {
      VarOf(product::VarSource::kColor, 4),
      VarOf(product::VarSource::kNormal, 3),
  };
  const FilmLayout layout =
      Planned(FrameOf({.first = {0, 0}, .end = {2, 2}}, vars));
  EXPECT_TRUE(HasPlaneOf(layout, product::VarSource::kNormal));
  EXPECT_FALSE(HasPlaneOf(layout, product::VarSource::kGuiding));
  EXPECT_FALSE(HasPlaneOf(FilmLayout(), product::VarSource::kColor));
}

// A product with a var of ranked entries has no film. No fold takes ranked
// entries, so no fold meets a plane it cannot fold.
TEST(PlanFilmTest, RefusesAVarOfRankedEntries) {
  std::array vars = {VarOf(product::VarSource::kColor, 4),
                     VarOf(product::VarSource::kDepth, 1)};
  vars.at(1).fold = product::FoldKind::kRankedEntries;
  EXPECT_FALSE(
      PlanFilm(FrameOf({.first = {}, .end = {2, 2}}, vars)).has_value());
}

// A count is a float32, exact up to 2²⁴ samples, so a product of more has
// no film. SamplesOf clamps a count read from a float to [0, 2²⁴], and
// counts a NaN as 0.
TEST(PlanFilmTest, CountsAtMostTheSamplesAFloatHoldsExactly) {
  const std::array vars = {VarOf(product::VarSource::kColor, 4)};
  product::FrameParameters frame = FrameOf({.first = {}, .end = {2, 2}}, vars);
  frame.samples_per_pixel = kMostSamplesCounted;
  EXPECT_TRUE(PlanFilm(frame).has_value());
  frame.samples_per_pixel += base::quantity::SampleCount(1);
  EXPECT_FALSE(PlanFilm(frame).has_value());
  EXPECT_EQ(SamplesOf(CountOf(kMostSamplesCounted)), kMostSamplesCounted);
  EXPECT_EQ(SamplesOf(1e30F), kMostSamplesCounted);
  EXPECT_EQ(SamplesOf(-3.0F), base::quantity::SampleCount(0));
  EXPECT_EQ(SamplesOf(std::nanf("")), base::quantity::SampleCount(0));
}

// An empty window takes no floats. A window whose end lies before its
// start still has its var's plane, of 0 pixels.
TEST(PlanFilmTest, TakesNoFloatsForAnEmptyWindow) {
  const std::array vars = {VarOf(product::VarSource::kColor, 4)};
  const FilmLayout layout =
      Planned(FrameOf({.first = {2, 2}, .end = {1, 4}}, vars));
  EXPECT_EQ(layout.Planes().size(), 1U);
  EXPECT_EQ(layout.pixels.Value(), 0U);
  EXPECT_EQ(layout.floats.Value(), 0U);
}

// A layout holds at most kMaxFilmPlanes var planes. A product with exactly
// that many vars has a film. A product with one more has none.
TEST(PlanFilmTest, HoldsAtMostItsCapacityOfPlanes) {
  const product::PixelWindow window{.first = {}, .end = {2, 2}};
  const std::vector<product::FilmVar> full(kMaxFilmPlanes);
  const FilmLayout layout = Planned(FrameOf(window, full));
  EXPECT_EQ(layout.Planes().size(), kMaxFilmPlanes);
  const std::vector<product::FilmVar> beyond(kMaxFilmPlanes + 1);
  EXPECT_FALSE(PlanFilm(FrameOf(window, beyond)).has_value());
}

// A pixel's index counts row by row from the window's top left. In an
// 8-wide window whose top left is (−2, −1), the first pixel is 0. The end of
// the first row is 7, the start of the second row 8, and the last pixel 47.
TEST(PixelIndexTest, CountsRowByRowFromTheWindowsTopLeft) {
  const product::PixelWindow window{.first = {-2, -1}, .end = {6, 5}};
  EXPECT_EQ(PixelIndexOf(window, {-2, -1}), base::quantity::PixelIndex(0));
  EXPECT_EQ(PixelIndexOf(window, {5, -1}), base::quantity::PixelIndex(7));
  EXPECT_EQ(PixelIndexOf(window, {-2, 0}), base::quantity::PixelIndex(8));
  EXPECT_EQ(PixelIndexOf(window, {5, 4}), base::quantity::PixelIndex(47));
}

// With n = 0, the mean is the batch's mean, whatever the film held before.
// This holds even for an infinite depth or a NaN left by another product.
TEST(UpdateMeanTest, IsTheBatchsMeanOverNoSample) {
  const PassCounts first = Counts(0, 4);
  EXPECT_EQ(UpdateMean(-7.0F, 0.25F, first), 0.25F);
  EXPECT_EQ(UpdateMean(kInfinite, 0.25F, first), 0.25F);
  EXPECT_EQ(UpdateMean(std::nanf(""), 0.25F, first), 0.25F);
}

// A batch of m samples weighs m / (n + m). 1 sample of mean 4 and 3 of
// mean 0 average to 1. 3 samples of mean 4 and 1 of mean 0 average to 3.
TEST(UpdateMeanTest, WeighsTheBatchByItsSamples) {
  EXPECT_EQ(UpdateMean(4.0F, 0.0F, Counts(1, 3)), 1.0F);
  EXPECT_EQ(UpdateMean(4.0F, 0.0F, Counts(3, 1)), 3.0F);
  EXPECT_EQ(UpdateMean(2.0F, 6.0F, Counts(2, 2)), 4.0F);
}

// An empty batch, m = 0, leaves the mean as it is, whatever its value.
TEST(UpdateMeanTest, KeepsTheMeanForAnEmptyBatch) {
  EXPECT_EQ(UpdateMean(2.0F, 9.0F, Counts(5, 0)), 2.0F);
}

// A constant stays exactly constant over many updates, as an alpha of 1
// must.
TEST(UpdateMeanTest, KeepsAConstantExact) {
  float mean = 1.0F;
  for (std::uint32_t before = 1; before < 100; before += 3) {
    mean = UpdateMean(mean, 1.0F, Counts(before, 3));
  }
  EXPECT_EQ(mean, 1.0F);
}

// The mean is infinite once one sample is infinite. A depth is infinite
// once any ray misses, whichever batch missed.
TEST(UpdateMeanTest, StaysInfiniteOnceASampleIs) {
  EXPECT_EQ(UpdateMean(kInfinite, 2.0F, Counts(4, 4)), kInfinite);
  EXPECT_EQ(UpdateMean(2.0F, kInfinite, Counts(4, 4)), kInfinite);
  EXPECT_EQ(UpdateMean(kInfinite, kInfinite, Counts(4, 4)), kInfinite);
}

}  // namespace
}  // namespace umbra::contract::film
