// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a device takes a pixel's samples into its device film
// (include/umbra/render/backend/pixel/accumulation.h). The film is right when
// each of its pixels holds the mean of the samples taken into it, and their
// number. So the tests check that:
//
// - each plane takes the channels its var holds, and 0 beyond them;
// - a later batch enters by the running mean, weighted by the pixel's own
//   count, not by the passes of the whole film;
// - a batch counts the samples the pixel kept, which may be none;
// - a depth may be infinite, and a debug build aborts on any other value that
//   is not finite;
// - a camera's exposure scales the color, and no other value.

#include "umbra/render/backend/pixel/accumulation.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

namespace umbra::render::backend::pixel {
namespace {

// The counts of an update: the film holds `before` passes, and the pixel
// kept `batch` samples of the batch.
contract::film::PassCounts Counts(std::uint32_t before, std::uint32_t batch) {
  return {.before = base::quantity::SampleCount(before),
          .batch = base::quantity::SampleCount(batch)};
}

// A var of `source` and `channels`, with no render buffer.
contract::product::FilmVar VarOf(contract::product::VarSource source,
                                 std::uint32_t channels) {
  return {.source = source,
          .pixels = {},
          .channels = base::quantity::ChannelCount(channels)};
}

// The frame of a product over `window`, with `vars`.
contract::product::FrameParameters FrameOf(
    const contract::product::PixelWindow& window,
    std::span<const contract::product::FilmVar> vars) {
  contract::product::FrameParameters frame;
  frame.image.window = window;
  frame.vars = vars;
  return frame;
}

// The film layout for `frame`. Fails the test when there is none.
contract::film::FilmLayout Planned(
    const contract::product::FrameParameters& frame) {
  const std::optional<contract::film::FilmLayout> layout =
      contract::film::PlanFilm(frame);
  if (!layout.has_value()) {
    ADD_FAILURE() << "no layout for " << frame.vars.size() << " vars";
    return {};
  }
  return *layout;
}

// Each plane takes the channels its var holds, and 0 beyond them. A first
// batch of 2 samples into pixel 1 of a 2 × 1 window fills every var.
TEST(AccumulatePixelTest, TakesInTheChannelsEachVarTakesAndZeroBeyond) {
  const std::array vars = {
      // Color into three channels: the plane drops alpha.
      VarOf(contract::product::VarSource::kColor, 3),
      // Depth into two: the second is 0.
      VarOf(contract::product::VarSource::kDepth, 2),
      VarOf(contract::product::VarSource::kNormal, 3),
      VarOf(contract::product::VarSource::kAlbedo, 3),
      VarOf(contract::product::VarSource::kGuiding, 3),
  };
  const contract::film::FilmLayout layout =
      Planned(FrameOf({.first = {}, .end = {2, 1}}, vars));
  std::vector<float> film(layout.floats.Value(), -1.0F);
  const PixelValue value{
      .color = {.xyz = {0.1F, 0.2F, 0.3F}},
      .alpha = 1.0F,
      .albedo = {.rgb = {0.4F, 0.5F, 0.6F}},
      .depth = base::quantity::Meters<float>(5.0F),
      .normal = {0.0F, 1.0F, 0.0F},
      .guiding = {0.6F, 0.0F, 0.8F},
  };
  // The first batch: the film takes the value as it is, and the pixel
  // counts its samples.
  AccumulatePixel(value, Counts(0, 2), base::quantity::PixelIndex(1), layout,
                  film);
  const std::vector<float> expected = {
      -1.0F, 2.0F,                            // counts
      -1.0F, -1.0F, -1.0F, 0.1F, 0.2F, 0.3F,  // color
      -1.0F, -1.0F, 5.0F,  0.0F,              // depth
      -1.0F, -1.0F, -1.0F, 0.0F, 1.0F, 0.0F,  // normal
      -1.0F, -1.0F, -1.0F, 0.4F, 0.5F, 0.6F,  // albedo
      -1.0F, -1.0F, -1.0F, 0.6F, 0.0F, 0.8F,  // guiding
  };
  EXPECT_EQ(film, expected);
}

// A later batch enters by the running mean. A second batch as large as the
// first moves the mean halfway to its value: depths 2 and 4 give 3.
TEST(AccumulatePixelTest, AveragesALaterBatchIn) {
  const std::array vars = {VarOf(contract::product::VarSource::kDepth, 1)};
  const contract::film::FilmLayout layout =
      Planned(FrameOf({.first = {}, .end = {1, 1}}, vars));
  std::vector<float> film(layout.floats.Value(), 0.0F);
  AccumulatePixel({.color = {},
                   .alpha = 0.0F,
                   .albedo = {},
                   .depth = base::quantity::Meters<float>(2.0F),
                   .normal = {},
                   .guiding = {}},
                  Counts(0, 4), base::quantity::PixelIndex(0), layout, film);
  AccumulatePixel({.color = {},
                   .alpha = 0.0F,
                   .albedo = {},
                   .depth = base::quantity::Meters<float>(4.0F),
                   .normal = {},
                   .guiding = {}},
                  Counts(4, 4), base::quantity::PixelIndex(0), layout, film);
  EXPECT_EQ(film, (std::vector<float>{8.0F, 3.0F}));
}

// The film takes the infinite depth of a ray that meets nothing. The mean
// becomes infinite, and stays infinite after a finite batch.
TEST(AccumulatePixelTest, TakesTheInfiniteDepthOfARayThatMeetsNothing) {
  const std::array vars = {VarOf(contract::product::VarSource::kDepth, 1)};
  const contract::film::FilmLayout layout =
      Planned(FrameOf({.first = {}, .end = {1, 1}}, vars));
  std::vector<float> film(layout.floats.Value(), 0.0F);
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  AccumulatePixel({.color = {},
                   .alpha = 0.0F,
                   .albedo = {},
                   .depth = base::quantity::Meters<float>(kInfinity),
                   .normal = {},
                   .guiding = {}},
                  Counts(0, 4), base::quantity::PixelIndex(0), layout, film);
  AccumulatePixel({.color = {},
                   .alpha = 0.0F,
                   .albedo = {},
                   .depth = base::quantity::Meters<float>(4.0F),
                   .normal = {},
                   .guiding = {}},
                  Counts(4, 4), base::quantity::PixelIndex(0), layout, film);
  EXPECT_EQ(film, (std::vector<float>{8.0F, kInfinity}));
}

#ifndef NDEBUG

// A debug build aborts on any other value that is not finite. Such a value
// would stay in the pixel for good. An infinite color and a NaN depth each
// abort.
TEST(AccumulatePixelDeathTest, AbortsOnAValueThatIsNotFinite) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const std::array vars = {VarOf(contract::product::VarSource::kColor, 4)};
  const contract::film::FilmLayout layout =
      Planned(FrameOf({.first = {}, .end = {1, 1}}, vars));
  std::vector<float> film(layout.floats.Value(), 0.0F);
  PixelValue infinite_color;
  infinite_color.color.xyz.at(1) = std::numeric_limits<float>::infinity();
  PixelValue nan_depth;
  nan_depth.depth =
      base::quantity::Meters<float>(std::numeric_limits<float>::quiet_NaN());
  for (const PixelValue& value : {infinite_color, nan_depth}) {
    EXPECT_DEATH(
        AccumulatePixel(value, Counts(0, 1), base::quantity::PixelIndex(0),
                        layout, film),
        "fatal: invariant broken: precondition: a pixel's values are finite");
  }
}

#endif

// Each pixel weighs what it holds by its own count, not by the film's
// passes. A pixel of 1 sample of depth 4 takes a batch of 3 samples of 0 to
// a mean of 1.
TEST(AccumulatePixelTest, WeighsWhatAPixelHoldsByItsOwnCount) {
  const std::array vars = {VarOf(contract::product::VarSource::kDepth, 1)};
  const contract::film::FilmLayout layout =
      Planned(FrameOf({.first = {}, .end = {1, 1}}, vars));
  std::vector<float> film = {1.0F, 4.0F};
  AccumulatePixel({.color = {},
                   .alpha = 0.0F,
                   .albedo = {},
                   .depth = base::quantity::Meters<float>(0.0F),
                   .normal = {},
                   .guiding = {}},
                  Counts(9, 3), base::quantity::PixelIndex(0), layout, film);
  EXPECT_EQ(film, (std::vector<float>{4.0F, 1.0F}));
}

// A pixel that kept none of its batch's samples counts none. In a film that
// holds passes, it keeps what it holds. In a film that holds none, it takes
// the depth 0 of no sample, so that nothing of an earlier product is left.
TEST(AccumulatePixelTest, TakesNothingFromAPixelThatKeptNoSample) {
  const std::array vars = {VarOf(contract::product::VarSource::kDepth, 1)};
  const contract::film::FilmLayout layout =
      Planned(FrameOf({.first = {}, .end = {1, 1}}, vars));
  const PixelValue none{.color = {},
                        .alpha = 1.0F,
                        .albedo = {},
                        .depth = base::quantity::Meters<float>(0.0F),
                        .normal = {},
                        .guiding = {}};
  std::vector<float> held = {2.0F, 4.0F};
  AccumulatePixel(none, Counts(2, 0), base::quantity::PixelIndex(0), layout,
                  held);
  EXPECT_EQ(held, (std::vector<float>{2.0F, 4.0F}));
  std::vector<float> stale = {2.0F, 4.0F};
  AccumulatePixel(none, Counts(0, 0), base::quantity::PixelIndex(0), layout,
                  stale);
  EXPECT_EQ(stale, (std::vector<float>{0.0F, 0.0F}));
}

// A camera's exposure scales the light, and nothing else. An exposure of 4
// takes a color of (1, 2, 3) to (4, 8, 12). The alpha, the albedo, the
// depth and the normal describe the scene, and stay as they are.
TEST(ExposedTest, ScalesTheColorAlone) {
  const PixelValue value{
      .color = {.xyz = {1.0F, 2.0F, 3.0F}},
      .alpha = 0.5F,
      .albedo = {.rgb = {0.1F, 0.2F, 0.3F}},
      .depth = base::quantity::Meters<float>(7.0F),
      .normal = {0.0F, 0.6F, 0.8F},
      .guiding = {},
  };
  const PixelValue exposed = Exposed(value, 4.0F);
  EXPECT_EQ(exposed.color.xyz, (std::array{4.0F, 8.0F, 12.0F}));
  EXPECT_EQ(exposed.alpha, 0.5F);
  EXPECT_EQ(exposed.albedo.rgb, value.albedo.rgb);
  EXPECT_EQ(exposed.depth, base::quantity::Meters<float>(7.0F));
  EXPECT_EQ(exposed.normal, value.normal);
}

}  // namespace
}  // namespace umbra::render::backend::pixel
