// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render node's partial films
// (include/umbra/contract/pass/product_passes.h). The tests check these
// properties:
//
// 1. HandedOver counts the passes of every device film handed over since the
//    last take, and a take empties them.
// 2. HandedOver never waits for a device that hands its film over. While a
//    hand-over is in progress, it gives the passes held before it.
//
// The test of the hand-over in progress waits at most a minute for
// HandedOver, so a HandedOver that waits fails rather than hangs.

#include "umbra/contract/pass/product_passes.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <latch>
#include <span>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

using PassCount = base::quantity::ImageTilePassTotal;

// The pixels of the films.
constexpr std::size_t kPixels = 2;

// The zone of the films' passes: one image tile, so that a pass of it is one
// pass of an image tile.
constexpr product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// The passes [first, end) of kZone.
film::ZonePasses Passes(std::uint32_t first, std::uint32_t end) {
  return film::ZonePasses(kZone, film::PassRanges{film::PassBatch{
                                     .first = base::quantity::PassIndex(first),
                                     .end = base::quantity::PassIndex(end),
                                 }});
}

// The layout of a film of kPixels pixels that holds its count plane alone.
film::FilmLayout CountsOnly() {
  film::FilmLayout layout;
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = film::FilmFloatCount(kPixels);
  return layout;
}

// Copies a film of one sample in each pixel.
std::expected<void, base::core::Error> OneSample(std::span<float> into) {
  std::ranges::fill(into, 1.0F);
  return {};
}

// The device films of two devices, and their partial films.
class PartialFilmsTest : public ::testing::Test {
 protected:
  const film::FilmLayout layout_ = CountsOnly();
  std::array<film::HostFilm, 2> films_;
  product::CopyRequest requests_;
  PartialFilms partial_{films_, layout_, {}, requests_};
};

// HandedOver counts the passes of every device film until a take sends them.
// Two devices hand over 2 and 3 passes, so it gives 5. The take sends those 5,
// and HandedOver gives 0. One more pass handed over makes it 1.
TEST_F(PartialFilmsTest, HandedOverCountsEveryFilmUntilTheTake) {
  ASSERT_TRUE(films_.at(0).Add(layout_, Passes(0, 2), OneSample).has_value());
  ASSERT_TRUE(films_.at(1).Add(layout_, Passes(2, 5), OneSample).has_value());
  EXPECT_EQ(partial_.HandedOver(), PassCount(5));

  PassCount sent;
  const PassCount taken =
      partial_.Take([&sent](const film::FilmBuffers& /*film*/,
                            const film::ZonePasses& ranges) {
        sent = film::ImageTilePasses(ranges);
      });
  EXPECT_EQ(taken, PassCount(5));
  EXPECT_EQ(sent, PassCount(5));
  EXPECT_EQ(partial_.HandedOver(), PassCount());

  ASSERT_TRUE(films_.at(1).Add(layout_, Passes(5, 6), OneSample).has_value());
  EXPECT_EQ(partial_.HandedOver(), PassCount(1));
}

// HandedOver never waits for a hand-over in progress. The first device has
// handed over 2 passes. The second is held in the middle of handing over 3.
// HandedOver returns meanwhile, and gives 2. Once the second is done, it gives
// 5.
TEST_F(PartialFilmsTest, HandedOverWaitsForNoHandOver) {
  ASSERT_TRUE(films_.at(0).Add(layout_, Passes(0, 2), OneSample).has_value());
  std::latch copying(1);
  std::latch release(1);
  std::jthread device([&] {
    const auto added = films_.at(1).Add(
        layout_, Passes(2, 5),
        [&](std::span<float> into) -> std::expected<void, base::core::Error> {
          copying.count_down();
          release.wait();
          return OneSample(into);
        });
    EXPECT_TRUE(added.has_value());
  });
  copying.wait();

  std::future<PassCount> read =
      std::async(std::launch::async, [this] { return partial_.HandedOver(); });
  const std::future_status status = read.wait_for(std::chrono::minutes(1));
  release.count_down();
  const PassCount during = read.get();
  device.join();

  EXPECT_EQ(status, std::future_status::ready);
  EXPECT_EQ(during, PassCount(2));
  EXPECT_EQ(partial_.HandedOver(), PassCount(5));
}

}  // namespace
}  // namespace umbra::contract::pass
