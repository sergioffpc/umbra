// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the film (see include/umbra/device/film.h): its layout, the
// indexing of its pixels, the running mean its pixels hold, and the
// placeholder integrator's pixel, the base colors of its samples' hits.
// A miss's normal, which nothing reads, is of unit length as every normal
// is, and adds nothing to the pixel's normal.
//
// The layout is right when the count plane, one float per pixel, starts
// the film, every var's plane starts where the one before ends and takes
// w·h·c floats with its var's fold kind, and when a pixel's index counts
// row by row from the data window's top left, overscan included: then a
// plane and its render buffer hold a pixel at the same index. No layout is
// made for a var of ranked entries, which nothing folds yet, nor for more
// samples than a count holds. A pixel's value is right when it is the mean
// of its samples, each of weight 1, which is what filter importance
// sampling makes the Monte Carlo estimate, whether they come in one batch
// of passes or in several, taken in by the running mean weighted by the
// pixel's own count; the tests trace with a stand-in whose hits they
// choose, so the mean is known.

#include "umbra/device/film.h"

#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "umbra/device/camera_rays.h"
#include "umbra/device/device.h"
#include "umbra/device/image.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/sampler.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::device {
namespace {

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
  EXPECT_EQ(UpdateMean(kNoHit, 0.25F, first), 0.25F);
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
// kNoHit once any ray misses, whichever batch missed.
TEST(UpdateMeanTest, StaysInfiniteOnceASampleIs) {
  EXPECT_EQ(UpdateMean(kNoHit, 2.0F, {.before = 4, .batch = 4}), kNoHit);
  EXPECT_EQ(UpdateMean(2.0F, kNoHit, {.before = 4, .batch = 4}), kNoHit);
  EXPECT_EQ(UpdateMean(kNoHit, kNoHit, {.before = 4, .batch = 4}), kNoHit);
}

TEST(AccumulatePixelTest, TakesInTheChannelsEachVarTakesAndZeroBeyond) {
  const std::array vars = {
      // Color into three channels: alpha is dropped.
      VarOf(VarSource::kColor, 3),
      // Depth into two: the second is 0.
      VarOf(VarSource::kDepth, 2),
      VarOf(VarSource::kNormal, 3),
      VarOf(VarSource::kAlbedo, 3),
  };
  const FilmLayout layout = Planned(FrameOf({.x_end = 2, .y_end = 1}, vars));
  std::vector<float> film(layout.floats, -1.0F);
  const PixelValue value{
      .color = {0.1F, 0.2F, 0.3F, 1.0F},
      .albedo = {0.4F, 0.5F, 0.6F},
      .depth = 5.0F,
      .normal = {0.0F, 1.0F, 0.0F},
  };
  // The first batch: the film takes the value as it is, and the pixel
  // counts its samples.
  AccumulatePixel(value, {.before = 0, .batch = 2}, 1, layout, film);
  const std::vector<float> expected = {
      -1.0F, 2.0F,                            // counts
      -1.0F, -1.0F, -1.0F, 0.1F, 0.2F, 0.3F,  // color
      -1.0F, -1.0F, 5.0F,  0.0F,              // depth
      -1.0F, -1.0F, -1.0F, 0.0F, 1.0F, 0.0F,  // normal
      -1.0F, -1.0F, -1.0F, 0.4F, 0.5F, 0.6F,  // albedo
  };
  EXPECT_EQ(film, expected);
}

// A second batch as large as the first halves the way to its value.
TEST(AccumulatePixelTest, AveragesALaterBatchIn) {
  const std::array vars = {VarOf(VarSource::kDepth, 1)};
  const FilmLayout layout = Planned(FrameOf({.x_end = 1, .y_end = 1}, vars));
  std::vector<float> film(layout.floats, 0.0F);
  AccumulatePixel({.color = {}, .albedo = {}, .depth = 2.0F, .normal = {}},
                  {.before = 0, .batch = 4}, 0, layout, film);
  AccumulatePixel({.color = {}, .albedo = {}, .depth = 4.0F, .normal = {}},
                  {.before = 4, .batch = 4}, 0, layout, film);
  EXPECT_EQ(film, (std::vector<float>{8.0F, 3.0F}));
}

// Each pixel weighs what it holds by its own count, not by the film's
// passes: a pixel of 1 sample of 4 takes a batch of 3 samples of 0 to 1.
TEST(AccumulatePixelTest, WeighsWhatAPixelHoldsByItsOwnCount) {
  const std::array vars = {VarOf(VarSource::kDepth, 1)};
  const FilmLayout layout = Planned(FrameOf({.x_end = 1, .y_end = 1}, vars));
  std::vector<float> film = {1.0F, 4.0F};
  AccumulatePixel({.color = {}, .albedo = {}, .depth = 0.0F, .normal = {}},
                  {.before = 9, .batch = 3}, 0, layout, film);
  EXPECT_EQ(film, (std::vector<float>{4.0F, 1.0F}));
}

// A camera that looks down -Z through a 4×4 image.
CameraModel TestCamera() {
  return {
      .resolution = {4.0F, 4.0F},
      .screen_min = {-1.0F, -1.0F},
      .screen_size = {2.0F, 2.0F},
      .near = 0.1F,
      .far = 100.0F,
  };
}

// A sampler cache, initialized.
std::vector<std::byte> SamplerCache() {
  std::vector<std::byte> cache(kSamplerCacheSize);
  InitializeSamplerCache(cache);
  return cache;
}

// +Z, the normal of the hits whose normal a test does not look at.
math::Normalf<math::World> Up() {
  return math::Normalf<math::World>::Along({0.0F, 0.0F, 1.0F});
}

// A miss is told by its distance; its normal is a placeholder, of unit
// length as every normal is, which nothing reads.
TEST(FirstHitTest, AMissHasANormalOfUnitLength) {
  const FirstHit miss;
  EXPECT_EQ(miss.distance, kNoHit);
  EXPECT_FLOAT_EQ(math::Length(miss.normal.AsVector()), 1.0F);
}

// The normal var sums the normals of hits only: where every sample
// misses, it is 0, whatever a miss's normal is.
TEST(PlaceholderPixelTest, HasNoNormalWhereEveryRayMeetsNothing) {
  const CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .passes = {.first = 0, .end = 4},
  };
  const auto trace = [](const CameraRay&) { return FirstHit{}; };
  EXPECT_EQ(PlaceholderPixel(sampling, 0, 0, trace).normal,
            (std::array{0.0F, 0.0F, 0.0F}));
}

// Every sample weighs 1: with hits alternating at 1 and 3 m, on red and
// blue, the depth is 2, the normals average to (0.5, 0.5, 0) and the color
// and the albedo to (0.5, 0, 0.5); every ray looks towards -Z.
TEST(PlaceholderPixelTest, IsTheMeanOfItsSamples) {
  const CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .passes = {.first = 0, .end = 4},
  };
  int traced = 0;
  float towards = 0.0F;
  const auto trace = [&traced, &towards](const CameraRay& ray) {
    ++traced;
    towards = ray.direction.z();
    // Half the hits at 1, half at 3, with normals along X and then Y.
    const bool first = traced % 2 == 1;
    return FirstHit{
        .distance = first ? 1.0F : 3.0F,
        .normal = math::Normalf<math::World>::FromImath(
            first ? Imath::V3f(1.0F, 0.0F, 0.0F)
                  : Imath::V3f(0.0F, 1.0F, 0.0F)),
        .base_color =
            first ? Imath::V3f(1.0F, 0.0F, 0.0F) : Imath::V3f(0.0F, 0.0F, 1.0F),
    };
  };
  const PixelValue value = PlaceholderPixel(sampling, 1, 2, trace);
  EXPECT_EQ(traced, 4);
  EXPECT_LT(towards, 0.0F);
  EXPECT_FLOAT_EQ(value.depth, 2.0F);
  EXPECT_FLOAT_EQ(value.normal.at(0), 0.5F);
  EXPECT_FLOAT_EQ(value.normal.at(1), 0.5F);
  EXPECT_FLOAT_EQ(value.normal.at(2), 0.0F);
  EXPECT_EQ(value.color, (std::array{0.5F, 0.0F, 0.5F, 1.0F}));
  EXPECT_EQ(value.albedo, (std::array{0.5F, 0.0F, 0.5F}));
}

// A ray that meets nothing adds black: one hit on white among four samples
// is a quarter gray.
TEST(PlaceholderPixelTest, IsBlackWhereRaysMeetNothing) {
  const CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .passes = {.first = 0, .end = 4},
  };
  int traced = 0;
  const auto trace = [&traced](const CameraRay&) {
    ++traced;
    return traced == 1 ? FirstHit{.distance = 1.0F,
                                  .normal = Up(),
                                  .base_color = Imath::V3f(1.0F)}
                       : FirstHit{};
  };
  const PixelValue value = PlaceholderPixel(sampling, 0, 0, trace);
  EXPECT_EQ(value.color, (std::array{0.25F, 0.25F, 0.25F, 1.0F}));
  EXPECT_EQ(value.albedo, (std::array{0.25F, 0.25F, 0.25F}));
}

// One ray of three meeting nothing makes the depth infinite, however the
// others hit, and a later hit does not bring it back.
TEST(PlaceholderPixelTest, IsAtNoHitWhenARayMeetsNothing) {
  const CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .passes = {.first = 0, .end = 3},
  };
  int traced = 0;
  const auto trace = [&traced](const CameraRay&) {
    ++traced;
    return traced == 2 ? FirstHit{}
                       : FirstHit{
                             .distance = 1.0F,
                             .normal = Up(),
                             .base_color = Imath::V3f(0.0F),
                         };
  };
  EXPECT_EQ(PlaceholderPixel(sampling, 0, 0, trace).depth, kNoHit);
}

// The RGB color of the pixel's samples over `passes`, with every ray
// hitting a surface whose base color is 0.5·ω + 0.5 of the ray's direction
// ω, so that each sample's color tells which ray it traced.
std::array<float, 3> ColorOver(const PassBatch& passes) {
  const CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .passes = passes,
  };
  const auto trace = [](const CameraRay& ray) {
    return FirstHit{
        .distance = 1.0F,
        .normal = Up(),
        .base_color = (0.5F * ray.direction.ToImath()) + Imath::V3f(0.5F),
    };
  };
  const PixelValue value = PlaceholderPixel(sampling, 2, 1, trace);
  return {value.color.at(0), value.color.at(1), value.color.at(2)};
}

// Pass s draws sample s of the pixel's sequence, whichever batch holds it:
// the running mean of two batches, [0, 3) then [3, 8), is the mean of the
// eight samples drawn in one, up to rounding.
TEST(PlaceholderPixelTest, DrawsTheSamplesOfItsPasses) {
  const std::array<float, 3> whole = ColorOver({.first = 0, .end = 8});
  const std::array<float, 3> first = ColorOver({.first = 0, .end = 3});
  const std::array<float, 3> rest = ColorOver({.first = 3, .end = 8});
  for (std::size_t channel = 0; channel < whole.size(); ++channel) {
    const float merged = UpdateMean(first.at(channel), rest.at(channel),
                                    {.before = 3, .batch = 5});
    EXPECT_NEAR(merged, whole.at(channel), 1e-6F);
  }
  // A later batch draws other samples than the first.
  EXPECT_NE(ColorOver({.first = 0, .end = 1}),
            ColorOver({.first = 1, .end = 2}));
}

// An empty batch traces nothing and gives zeros, which UpdateMean ignores.
TEST(PlaceholderPixelTest, TracesNothingForAnEmptyBatch) {
  const CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .passes = {.first = 4, .end = 4},
  };
  int traced = 0;
  const auto trace = [&traced](const CameraRay&) {
    ++traced;
    return FirstHit{
        .distance = 2.0F,
        .normal = Up(),
        .base_color = Imath::V3f(0.0F),
    };
  };
  EXPECT_EQ(PlaceholderPixel(sampling, 3, 3, trace).depth, 0.0F);
  EXPECT_EQ(traced, 0);
}

}  // namespace
}  // namespace umbra::device
