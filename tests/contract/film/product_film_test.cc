// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the product film (include/umbra/contract/film/product_film.h). The
// product film is the coordinator node's double-buffered fold of a product's
// partial films. The tests check these properties:
//
// 1. Partial films fold chunk by chunk, in any order, cut at any pixel.
//    Each pixel ends at the mean of the partial films' values, weighted by
//    their counts of that pixel. That is the mean of every sample, even
//    where one partial film's pixels hold different counts.
// 2. The product film refuses a chunk that ends within a pixel.
// 3. A partial film cut short leaves the product film as it was. Its
//    passes return to render again, so every pass folds once.
// 4. A render node may send a partial film of the product only when no
//    other partial film of it is arriving. The others wait in the order
//    they ask. The product film knows the passes of the film arriving.
// 5. Films of different zones fold into one product film, each pixel by its
//    own count, and the product film holds the passes of each zone.
// 6. A partial film arrives as the film of its zones
//    (include/umbra/contract/film/zone_pixels.h). It folds to the same image
//    as a film of the whole image with the same samples does. The pixels
//    outside its zones stay as they were.
// 7. A film of zones cut short leaves the image as it was, and the films
//    that fold after it give the image that they give without it.
//
// Most films are of one zone, kImage, the whole image of two pixels. Each
// pixel is an image tile of its own. The tests of the film of zones take an
// image of 4 × 2 pixels, cut into two image tiles of 2 × 2:
//
//   pixels               image tiles
//    0  1 │ 2  3              0 │ 1
//    4  5 │ 6  7

#include "umbra/contract/film/product_film.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

using ::umbra::base::quantity::PassCount;
using ::umbra::contract::film::FilmLayout;

// The pixels of the films, and the channels of their one var.
constexpr std::size_t kPixels = 2;
constexpr std::uint32_t kChannels = 3;
// The floats of a film: the count plane's floats, then the var plane's.
constexpr std::size_t kFloats = kPixels + (kPixels * kChannels);
// The same floats, as a film counts them.
constexpr FilmFloatCount kFilmFloats(kFloats);

// The zone of image tiles [first, end).
constexpr product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// The whole image of the films: one image tile for each pixel.
constexpr product::Zone kImage = ZoneOf(0, kPixels);

// `passes` passes in each image tile of kImage.
ZonePasses InImage(PassCount passes) { return ZonePasses(kImage, passes); }

// The render node of id `id`.
base::identity::RenderNodeId RenderNode(std::uint32_t id) {
  return base::identity::RenderNodeId{id};
}

// Returns the layout of a film of kPixels pixels, whose one var has
// kChannels channels. The count plane comes first, then the var's plane.
FilmLayout TwoPixels() {
  FilmLayout layout;
  layout.storage.at(0) = {.offset = FilmFloatIndex(kPixels),
                          .channels = base::quantity::ChannelCount(kChannels)};
  layout.count = PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = kFilmFloats;
  return layout;
}

// The image tiles of the two pixels: one image tile for each pixel.
FilmImageTiles PixelImageTiles() {
  return {{.first = {0, 0}, .end = {kPixels, 1}},
          {1, 1},
          product::ImageTileOrder::kScanline};
}

// A partial film, as a film of the whole image. It holds the passes its
// means average, in each zone, and its floats: each pixel's count, then the
// means. A pixel outside its zones has a count of 0.
struct TestFilm {
  ZonePasses passes;
  std::vector<float> floats;
};

// Returns a partial film whose pixels hold `counts` samples, and the passes
// of `passes`. Its means start at `base`, and each float is 0.25 more than the
// one before. So the means differ from film to film and from float to float.
TestFilm FilmOf(ZonePasses passes, std::array<float, kPixels> counts,
                float base) {
  TestFilm film{.passes = std::move(passes), .floats = {}};
  film.floats.assign(counts.begin(), counts.end());
  for (std::size_t index = 0; index < kPixels * kChannels; ++index) {
    film.floats.push_back(base + (0.25F * static_cast<float>(index)));
  }
  return film;
}

// Returns a partial film of `passes` passes of kImage whose pixels hold
// `counts` samples.
TestFilm FilmOf(PassCount passes, std::array<float, kPixels> counts,
                float base) {
  return FilmOf(InImage(passes), counts, base);
}

// Returns a partial film of `passes` passes of kImage in which every pixel
// holds a sample of each.
TestFilm FilmOf(PassCount passes, float base) {
  const auto samples = static_cast<float>(passes.Value());
  return FilmOf(InImage(passes), {samples, samples}, base);
}

// The floats of `film` as the film of its zones carries them: the counts of
// the pixels of its zones, then their means. Each pixel is an image tile, so
// the pixels of the zones go in the order of the whole film.
std::vector<float> ZoneFloatsOf(const TestFilm& film) {
  const auto holds = [&film](std::size_t pixel) {
    const auto tile = static_cast<std::uint32_t>(pixel);
    return film.passes.In(ZoneOf(tile, tile + 1)) > PassCount();
  };
  std::vector<float> floats;
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    if (holds(pixel)) {
      floats.push_back(film.floats.at(pixel));
    }
  }
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    for (std::size_t channel = 0; holds(pixel) && channel < kChannels;
         ++channel) {
      floats.push_back(film.floats.at(kPixels + (pixel * kChannels) + channel));
    }
  }
  return floats;
}

// Sends `floats`, the film of the zones of `passes`, from render node
// `sender` into `fold`, once granted. Each chunk ends at the next float
// index of `ends`, and the last is the film's end. Expects every step to
// succeed.
void SendFloats(ProductFilm& fold, base::identity::RenderNodeId sender,
                const ZonePasses& passes, std::span<const float> floats,
                std::span<const std::size_t> ends) {
  ASSERT_TRUE(
      fold.Begin(sender, passes, FilmFloatCount(floats.size())).has_value());
  std::size_t first = 0;
  for (const std::size_t end : ends) {
    const auto whole =
        fold.Fold(sender, std::as_bytes(floats.subspan(first, end - first)));
    ASSERT_TRUE(whole.has_value()) << whole.error().message();
    EXPECT_EQ(*whole, end == floats.size());
    first = end;
  }
}

// Sends `film` as the film of its zones, in chunks that end at `ends`.
void SendWhole(ProductFilm& fold, base::identity::RenderNodeId sender,
               const TestFilm& film, std::span<const std::size_t> ends) {
  const std::vector<float> floats = ZoneFloatsOf(film);
  SendFloats(fold, sender, film.passes, floats, ends);
}

// Sends `film` as the film of its zones, in one chunk.
void SendWhole(ProductFilm& fold, base::identity::RenderNodeId sender,
               const TestFilm& film) {
  const std::vector<float> floats = ZoneFloatsOf(film);
  const std::vector<std::size_t> ends = {floats.size()};
  SendFloats(fold, sender, film.passes, floats, ends);
}

// Returns the film that folding `films` must give, computed in double.
// Each pixel's count is the sum of the films' counts. Each float of the var
// is the mean of the films' values, weighted by each film's count of that
// pixel. That weighted mean is the mean of every sample of the pixel.
std::vector<double> WeightedMean(std::span<const TestFilm> films) {
  std::vector<double> expected(kFloats, 0.0);
  for (const TestFilm& film : films) {
    for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
      const auto weight = static_cast<double>(film.floats.at(pixel));
      expected.at(pixel) += weight;
      for (std::size_t channel = 0; channel < kChannels; ++channel) {
        const std::size_t index = kPixels + (pixel * kChannels) + channel;
        expected.at(index) +=
            weight * static_cast<double>(film.floats.at(index));
      }
    }
  }
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    for (std::size_t channel = 0; channel < kChannels; ++channel) {
      expected.at(kPixels + (pixel * kChannels) + channel) /=
          expected.at(pixel);
    }
  }
  return expected;
}

// Expects `fold`'s film to equal `expected`, to within 10⁻⁵.
void ExpectFilm(const ProductFilm& fold, const std::vector<double>& expected) {
  ASSERT_EQ(fold.film().size(), expected.size());
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_NEAR(static_cast<double>(fold.film()[index]), expected.at(index),
                1e-5)
        << "float " << index;
  }
}

// Returns a product film with room for two films of TwoPixels, started.
ProductFilm Started() {
  auto fold = ProductFilm::Reserve(kFilmFloats);
  EXPECT_TRUE(fold.has_value());
  EXPECT_TRUE(fold->Start(TwoPixels(), PixelImageTiles()).has_value());
  return *std::move(fold);
}

// Partial films fold to the mean weighted by counts, in any order and cut
// at any pixel. Three partial films fold in three orders, with chunks cut
// four ways. Each fold matches the weighted mean computed in double.
TEST(ProductFilmTest, FoldsInAnyOrderToTheMeanWeightedByCounts) {
  const std::vector<TestFilm> films = {
      FilmOf(PassCount(2), 1.0F),
      FilmOf(PassCount(2), -3.0F),
      FilmOf(PassCount(6), 10.0F),
  };
  const std::vector<double> expected = WeightedMean(films);
  const std::vector<std::vector<std::size_t>> orders = {
      {0, 1, 2}, {2, 1, 0}, {1, 2, 0}};
  // The chunks end at every pixel, at the planes' ends, or at the film's
  // end only.
  const std::vector<std::vector<std::size_t>> cuts = {
      {1, 2, 5, 8}, {2, 8}, {5, 8}, {8}};
  for (const auto& order : orders) {
    ProductFilm fold = Started();
    std::size_t cut = 0;
    for (const std::size_t index : order) {
      ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
      SendWhole(fold, RenderNode(1), films.at(index),
                cuts.at(cut % cuts.size()));
      ++cut;
    }
    EXPECT_EQ(fold.folded(), InImage(PassCount(10)));
    EXPECT_EQ(fold.films().Value(), 3U);
    ExpectFilm(fold, expected);
  }
}

// Each pixel folds by its own count, not by the partial film's passes. The
// two partial films hold different counts in each pixel.
TEST(ProductFilmTest, WeighsEachPixelByItsOwnCount) {
  // The first film holds 4 passes, but its second pixel has 1 sample. The
  // second film holds 8 passes, but its first pixel has 7 samples. Each
  // pixel's mean is the mean of its own samples, and its count is their sum.
  const std::vector<TestFilm> films = {
      FilmOf(PassCount(4), {4.0F, 1.0F}, 2.0F),
      FilmOf(PassCount(8), {7.0F, 8.0F}, -6.0F),
  };
  ProductFilm fold = Started();
  for (const TestFilm& film : films) {
    ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    SendWhole(fold, RenderNode(1), film);
  }
  EXPECT_EQ(fold.film()[0], 11.0F);
  EXPECT_EQ(fold.film()[1], 9.0F);
  // The first channel of each pixel:
  //
  //   pixel 0: (4·2 + 7·(−6)) / 11
  //   pixel 1: (1·2.75 + 8·(−5.25)) / 9
  EXPECT_NEAR(fold.film()[2], ((4.0 * 2.0) + (7.0 * -6.0)) / 11.0, 1e-5);
  EXPECT_NEAR(fold.film()[5], ((1.0 * 2.75) + (8.0 * -5.25)) / 9.0, 1e-5);
  ExpectFilm(fold, WeightedMean(films));
}

// The product film refuses a chunk that ends within a pixel or within a
// float. A chunk that ends on a pixel's last float folds.
TEST(ProductFilmTest, RefusesAChunkThatEndsWithinAPixel) {
  ProductFilm fold = Started();
  const TestFilm film = FilmOf(PassCount(1), 1.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(fold.Begin(RenderNode(1), film.passes, kFilmFloats).has_value());
  const std::span<const float> floats(film.floats);
  // The counts fold. A chunk that ends on the var's second channel does
  // not.
  ASSERT_TRUE(
      fold.Fold(RenderNode(1), std::as_bytes(floats.first(2))).has_value());
  EXPECT_FALSE(fold.Fold(RenderNode(1), std::as_bytes(floats.subspan(2, 2)))
                   .has_value());
  // Nor does a chunk that ends within a float.
  EXPECT_FALSE(
      fold.Fold(RenderNode(1), std::as_bytes(floats.subspan(2, 3)).first(10))
          .has_value());
  // The whole pixel folds.
  EXPECT_TRUE(fold.Fold(RenderNode(1), std::as_bytes(floats.subspan(2, 3)))
                  .has_value());
}

// A started product film holds no sample in any pixel, even after another
// frame. One frame folds, and the next frame starts. After one partial film of
// the next frame, the product film equals that partial film exactly.
TEST(ProductFilmTest, StartsEveryPixelAtNoSample) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), FilmOf(PassCount(3), 1.0F));
  // The next frame's product film starts from no sample in either pixel.
  ASSERT_TRUE(fold.Start(TwoPixels(), PixelImageTiles()).has_value());
  const TestFilm next = FilmOf(PassCount(2), 5.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), next);
  EXPECT_TRUE(std::ranges::equal(fold.film(), next.floats));
}

// A started product film holds nothing of the frame before: its means are 0
// too. So the pixels that no film of the frame reaches, as those of a frame
// suspended before its last image tiles began, are empty in its image.
TEST(ProductFilmTest, StartsEveryMeanAtZero) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), FilmOf(PassCount(3), 1.0F));
  ASSERT_TRUE(fold.Start(TwoPixels(), PixelImageTiles()).has_value());
  EXPECT_TRUE(std::ranges::all_of(fold.film(),
                                  [](float value) { return value == 0.0F; }));
}

// A partial film cut short leaves the product film as it was, and returns
// its passes. Render node 2 drops after 5 of 8 floats. Render node 1 renders
// those passes again, and they fold once.
TEST(ProductFilmTest, AFilmCutShortLeavesTheFoldIntactAndItsPassesToRedo) {
  ProductFilm fold = Started();
  const TestFilm first = FilmOf(PassCount(4), 2.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), first);
  const std::vector<float> before(fold.film().begin(), fold.film().end());

  // Render node 2 sends part of its partial film, then its connection
  // drops.
  const TestFilm cut = FilmOf(PassCount(3), 50.0F);
  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(fold.Begin(RenderNode(2), cut.passes, kFilmFloats).has_value());
  ASSERT_TRUE(
      fold.Fold(RenderNode(2), std::as_bytes(std::span(cut.floats).first(5)))
          .has_value());
  EXPECT_EQ(fold.Drop(RenderNode(2)), cut.passes);

  EXPECT_EQ(fold.folded(), first.passes);
  EXPECT_TRUE(std::ranges::equal(fold.film(), before));

  // Render node 1 renders those passes again, and they fold once.
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  const std::vector<std::size_t> ends = {2, 8};
  SendWhole(fold, RenderNode(1), cut, ends);
  EXPECT_EQ(fold.folded(), InImage(PassCount(7)));
  ExpectFilm(fold, WeightedMean(std::vector<TestFilm>{first, cut}));
}

// The product film knows the passes of the film arriving from each render
// node, from its header until its last chunk folds or it drops. Render
// node 1's film of passes 0 to 2 arrives, then folds. Render node 2's film
// of passes 2 to 4 arrives, then drops.
TEST(ProductFilmTest, KnowsThePassesOfTheFilmArrivingFromARenderNode) {
  ProductFilm fold = Started();
  const TestFilm first = FilmOf(PassCount(2), 1.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(1)), ZonePasses());
  ASSERT_TRUE(fold.Begin(RenderNode(1), first.passes, kFilmFloats).has_value());
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(1)), first.passes);
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(2)), ZonePasses());
  ASSERT_TRUE(fold.Fold(RenderNode(1), std::as_bytes(std::span(first.floats)))
                  .has_value());
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(1)), ZonePasses());

  const TestFilm second = FilmOf(PassCount(2), 2.0F);
  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(
      fold.Begin(RenderNode(2), second.passes, kFilmFloats).has_value());
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(2)), second.passes);
  EXPECT_EQ(fold.Drop(RenderNode(2)), second.passes);
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(2)), ZonePasses());
}

// A product film resumed from a checkpoint folds the rest as one partial
// film of its passes. The checkpoint holds passes 0 to 5. A partial film of
// passes 5 to 8 folds to their weighted mean.
TEST(ProductFilmTest, TheRestFoldsIntoAResumedFilmAsOneFilmOfItsPasses) {
  ProductFilm fold = Started();
  const TestFilm checkpoint = FilmOf(PassCount(5), 4.0F);
  ASSERT_TRUE(fold.Resume(checkpoint.passes, checkpoint.floats).has_value());
  EXPECT_EQ(fold.folded(), checkpoint.passes);
  EXPECT_TRUE(std::ranges::equal(fold.film(), checkpoint.floats));
  EXPECT_EQ(fold.films().Value(), 0U);

  const TestFilm rest = FilmOf(PassCount(3), -1.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), rest);
  ExpectFilm(fold, WeightedMean(std::vector<TestFilm>{checkpoint, rest}));
}

// A resume refuses a film whose size differs from the layout's. The layout
// takes 8 floats, and the film has 4. Nothing folds.
TEST(ProductFilmTest, RefusesAResumedFilmOfAnotherSize) {
  ProductFilm fold = Started();
  const std::vector<float> short_film(4, 1.0F);
  EXPECT_FALSE(fold.Resume(InImage(PassCount(1)), short_film).has_value());
  EXPECT_EQ(fold.folded(), ZonePasses());
}

// The product film grants one partial film at a time, in the order the
// render nodes ask. Render nodes 1, 3 and 2 ask in that order. Render node
// 1 sends first, and a render node that drops is skipped.
TEST(ProductFilmTest, GrantsOneFilmAtATimeInTheOrderAsked) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  EXPECT_EQ(fold.Ready(RenderNode(3)), ProductFilm::Answer::kWait);
  EXPECT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kWait);

  // No other partial film begins while render node 1's is arriving.
  const TestFilm film = FilmOf(PassCount(1), 1.0F);
  EXPECT_FALSE(fold.Begin(RenderNode(3), film.passes, kFilmFloats).has_value());
  ASSERT_TRUE(fold.Begin(RenderNode(1), film.passes, kFilmFloats).has_value());
  ASSERT_TRUE(
      fold.Fold(RenderNode(1), std::as_bytes(std::span(film.floats).first(2)))
          .has_value());
  // Nor does a second partial film of render node 1.
  EXPECT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kWait);
  EXPECT_FALSE(fold.GrantNext().has_value());
  const auto whole = fold.Fold(
      RenderNode(1), std::as_bytes(std::span(film.floats).subspan(2)));
  ASSERT_TRUE(whole.has_value());
  EXPECT_TRUE(*whole);

  // Then the others get the grant, in the order they ask. A render node
  // that drops is skipped.
  EXPECT_EQ(fold.GrantNext(), RenderNode(3));
  EXPECT_EQ(fold.Drop(RenderNode(3)), ZonePasses());
  EXPECT_EQ(fold.GrantNext(), RenderNode(2));
  EXPECT_EQ(fold.Drop(RenderNode(2)), ZonePasses());
  EXPECT_EQ(fold.GrantNext(), RenderNode(1));
}

// The product film says which render node holds the grant, and which ones
// wait for it. Render node 1 asks first and holds it. Render node 2 waits,
// and holds it once render node 1 has dropped.
TEST(ProductFilmTest, SaysWhichRenderNodeHoldsTheGrantAndWhichWait) {
  ProductFilm fold = Started();
  EXPECT_FALSE(fold.IsGranted(RenderNode(1)));
  EXPECT_FALSE(fold.IsWaiting(RenderNode(1)));
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kWait);
  EXPECT_TRUE(fold.IsGranted(RenderNode(1)));
  EXPECT_FALSE(fold.IsWaiting(RenderNode(1)));
  EXPECT_FALSE(fold.IsGranted(RenderNode(2)));
  EXPECT_TRUE(fold.IsWaiting(RenderNode(2)));

  EXPECT_EQ(fold.Drop(RenderNode(1)), ZonePasses());
  EXPECT_EQ(fold.GrantNext(), RenderNode(2));
  EXPECT_FALSE(fold.IsGranted(RenderNode(1)));
  EXPECT_TRUE(fold.IsGranted(RenderNode(2)));
  EXPECT_FALSE(fold.IsWaiting(RenderNode(2)));
}

// The product film refuses a partial film that does not fold: one of
// another size, or chunks beyond its floats.
TEST(ProductFilmTest, RefusesAFilmThatDoesNotFold) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), FilmOf(PassCount(2), 1.0F));

  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  // The product film refuses a partial film of another size.
  EXPECT_FALSE(fold.Begin(RenderNode(1), InImage(PassCount(1)),
                          kFilmFloats - FilmFloatCount(1))
                   .has_value());
  // It refuses a film whose floats are not those of its zones' pixels: a
  // film of one of the two image tiles with the floats of both.
  EXPECT_FALSE(fold.Begin(RenderNode(1), ZonePasses(ZoneOf(0, 1), PassCount(1)),
                          kFilmFloats)
                   .has_value());
  // It refuses a film of a zone beyond the image's image tiles, and one of no
  // zone.
  EXPECT_FALSE(fold.Begin(RenderNode(1), ZonePasses(ZoneOf(1, 3), PassCount(1)),
                          kFilmFloats)
                   .has_value());
  EXPECT_FALSE(
      fold.Begin(RenderNode(1), ZonePasses(), FilmFloatCount()).has_value());
  // It refuses chunks beyond the partial film's floats.
  ASSERT_TRUE(fold.Begin(RenderNode(1), InImage(PassCount(1)), kFilmFloats)
                  .has_value());
  const std::vector<float> beyond(kFloats + 1, 1.0F);
  EXPECT_FALSE(
      fold.Fold(RenderNode(1), std::as_bytes(std::span(beyond))).has_value());
}

// Films of different zones fold into one product film. Each pixel is an image
// tile of its own. The first film holds the passes 0 to 3 of pixel 0, the
// second those of pixel 1, and the third the passes 4 to 7 of pixel 0. Each
// arrives as the film of its zone, which holds one pixel. Each pixel ends at
// the mean of its own samples, and the product film holds the passes of each
// zone.
TEST(ProductFilmTest, FoldsFilmsOfDifferentZonesAndPasses) {
  const std::vector<TestFilm> films = {
      FilmOf(ZonePasses(ZoneOf(0, 1), PassCount(4)), {4.0F, 0.0F}, 1.0F),
      FilmOf(ZonePasses(ZoneOf(1, 2), PassCount(4)), {0.0F, 4.0F}, -2.0F),
      FilmOf(ZonePasses(ZoneOf(0, 1), PassCount(4)), {4.0F, 0.0F}, 6.0F),
  };
  ProductFilm fold = Started();
  for (const TestFilm& film : films) {
    ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    SendWhole(fold, RenderNode(1), film);
  }
  ZonePasses folded(ZoneOf(0, 1), PassCount(8));
  folded.Add(ZoneOf(1, 2), PassCount(4));
  EXPECT_EQ(fold.folded(), folded);
  EXPECT_EQ(fold.film()[0], 8.0F);
  EXPECT_EQ(fold.film()[1], 4.0F);
  ExpectFilm(fold, WeightedMean(films));
}

// The wide image of the file's description: 4 × 2 pixels with one var of
// kChannels channels, cut into two image tiles of 2 × 2.
constexpr std::size_t kWidePixels = 8;
constexpr std::size_t kWideFloats = kWidePixels + (kWidePixels * kChannels);
constexpr product::PixelWindow kWideWindow{.first = {0, 0}, .end = {4, 2}};
// The pixels of each of its image tiles, in the order of a film of zones:
// row by row within the image tile.
constexpr std::array<std::array<std::size_t, 4>, 2> kWideImageTiles = {{
    {0, 1, 4, 5},
    {2, 3, 6, 7},
}};

// The layout of a film of the wide image.
FilmLayout WideLayout() {
  FilmLayout layout;
  layout.storage.at(0) = {.offset = FilmFloatIndex(kWidePixels),
                          .channels = base::quantity::ChannelCount(kChannels)};
  layout.count = PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kWidePixels);
  layout.floats = FilmFloatCount(kWideFloats);
  return layout;
}

// A product film of the wide image, started.
ProductFilm WideStarted() {
  auto fold = ProductFilm::Reserve(FilmFloatCount(kWideFloats));
  EXPECT_TRUE(fold.has_value());
  EXPECT_TRUE(fold->Start(WideLayout(),
                          FilmImageTiles(kWideWindow, {2, 2},
                                         product::ImageTileOrder::kScanline))
                  .has_value());
  return *std::move(fold);
}

// A film of the wide image that holds `passes` passes of its image tile
// `tile`. The pixels of the image tile count `counts` samples, in the image
// tile's order, and every other pixel counts none. The means start at `base`,
// and each float is 0.25 more than the one before.
TestFilm WideFilmOf(std::uint32_t tile, PassCount passes,
                    std::array<float, 4> counts, float base) {
  TestFilm film{.passes = ZonePasses(ZoneOf(tile, tile + 1), passes),
                .floats = std::vector<float>(kWidePixels, 0.0F)};
  for (std::size_t index = 0; index < counts.size(); ++index) {
    film.floats.at(kWideImageTiles.at(tile).at(index)) = counts.at(index);
  }
  for (std::size_t index = 0; index < kWidePixels * kChannels; ++index) {
    film.floats.push_back(base + (0.25F * static_cast<float>(index)));
  }
  return film;
}

// The floats of `film`, a film of the wide image, as the film of the image
// tiles `tiles` carries them: the counts of their pixels, then the means,
// image tile by image tile.
std::vector<float> WideFloatsOf(const TestFilm& film,
                                std::span<const std::uint32_t> tiles) {
  std::vector<std::size_t> pixels;
  for (const std::uint32_t tile : tiles) {
    pixels.insert(pixels.end(), kWideImageTiles.at(tile).begin(),
                  kWideImageTiles.at(tile).end());
  }
  std::vector<float> floats;
  for (const std::size_t pixel : pixels) {
    floats.push_back(film.floats.at(pixel));
  }
  for (const std::size_t pixel : pixels) {
    for (std::size_t channel = 0; channel < kChannels; ++channel) {
      floats.push_back(
          film.floats.at(kWidePixels + (pixel * kChannels) + channel));
    }
  }
  return floats;
}

// The floats of `film`, a film of one image tile of the wide image, as the
// film of its zone carries them: 4 counts, then 12 means.
std::vector<float> WideZoneFloatsOf(const TestFilm& film) {
  const std::array tiles = {film.passes.zones().front().zone.first.Value()};
  return WideFloatsOf(film, tiles);
}

// The film that folding `films` of the wide image must give, computed in
// double: each pixel's count is the sum of the films' counts, and each mean
// is weighted by each film's count of its pixel. A pixel that no film holds
// keeps a count and means of 0.
std::vector<double> WideWeightedMean(std::span<const TestFilm> films) {
  std::vector<double> expected(kWideFloats, 0.0);
  for (const TestFilm& film : films) {
    for (std::size_t pixel = 0; pixel < kWidePixels; ++pixel) {
      const auto weight = static_cast<double>(film.floats.at(pixel));
      expected.at(pixel) += weight;
      for (std::size_t channel = 0; channel < kChannels; ++channel) {
        const std::size_t index = kWidePixels + (pixel * kChannels) + channel;
        expected.at(index) +=
            weight * static_cast<double>(film.floats.at(index));
      }
    }
  }
  for (std::size_t pixel = 0; pixel < kWidePixels; ++pixel) {
    for (std::size_t channel = 0;
         expected.at(pixel) > 0.0 && channel < kChannels; ++channel) {
      expected.at(kWidePixels + (pixel * kChannels) + channel) /=
          expected.at(pixel);
    }
  }
  return expected;
}

// A film of some zones folds to the same image as the whole film does. Three
// films of one image tile each fold into one product film as films of their
// zones, of 16 floats, in chunks cut three ways. They fold into another as
// films of the whole image, of 32 floats, with a count of 0 outside the image
// tile. Both product films end at the same image, which is the weighted mean
// of the samples.
TEST(ProductFilmTest, AFilmOfSomeZonesFoldsToTheSameImageAsTheWholeFilm) {
  const std::vector<TestFilm> films = {
      WideFilmOf(1, PassCount(4), {4.0F, 4.0F, 4.0F, 4.0F}, 1.0F),
      WideFilmOf(0, PassCount(2), {2.0F, 2.0F, 2.0F, 2.0F}, -3.0F),
      WideFilmOf(1, PassCount(3), {3.0F, 2.0F, 3.0F, 1.0F}, 10.0F),
  };
  // The chunks of a film of a zone end at every pixel, at the count plane's
  // end, or at the film's end only.
  const std::vector<std::vector<std::size_t>> cuts = {
      {1, 2, 3, 4, 7, 10, 13, 16}, {4, 16}, {16}};
  const ZonePasses image(ZoneOf(0, 2), PassCount(1));
  ProductFilm zones = WideStarted();
  ProductFilm whole = WideStarted();
  std::size_t cut = 0;
  for (const TestFilm& film : films) {
    ASSERT_EQ(zones.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    const std::vector<float> floats = WideZoneFloatsOf(film);
    ASSERT_EQ(floats.size(), 16U);
    SendFloats(zones, RenderNode(1), film.passes, floats,
               cuts.at(cut % cuts.size()));
    ++cut;
    ASSERT_EQ(whole.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    const std::vector<std::size_t> once = {kWideFloats};
    const std::array<std::uint32_t, 2> both = {0, 1};
    SendFloats(whole, RenderNode(1), image, WideFloatsOf(film, both), once);
  }
  ASSERT_EQ(zones.film().size(), kWideFloats);
  for (std::size_t index = 0; index < kWideFloats; ++index) {
    EXPECT_FLOAT_EQ(zones.film()[index], whole.film()[index])
        << "float " << index;
  }
  ExpectFilm(zones, WideWeightedMean(films));
  ZonePasses folded(ZoneOf(0, 1), PassCount(2));
  folded.Add(ZoneOf(1, 2), PassCount(7));
  EXPECT_EQ(zones.folded(), folded);
  EXPECT_EQ(zones.films().Value(), 3U);
}

// A film of a zone leaves the pixels outside its zone as they are. One film
// folds into the image tile 0. A film of the image tile 1 then changes none
// of the image tile 0's floats, and a second film of the image tile 0 folds
// with the first.
TEST(ProductFilmTest, AFilmOfAZoneLeavesTheOtherPixelsAsTheyAre) {
  const TestFilm left =
      WideFilmOf(0, PassCount(2), {2.0F, 2.0F, 2.0F, 2.0F}, 5.0F);
  const TestFilm right =
      WideFilmOf(1, PassCount(4), {4.0F, 4.0F, 4.0F, 4.0F}, -1.0F);
  const TestFilm again =
      WideFilmOf(0, PassCount(6), {6.0F, 6.0F, 6.0F, 6.0F}, 9.0F);
  const std::vector<std::size_t> once = {16};
  ProductFilm fold = WideStarted();
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendFloats(fold, RenderNode(1), left.passes, WideZoneFloatsOf(left), once);
  const std::vector<float> before(fold.film().begin(), fold.film().end());

  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kSend);
  SendFloats(fold, RenderNode(2), right.passes, WideZoneFloatsOf(right), once);
  for (const std::size_t pixel : kWideImageTiles.at(0)) {
    EXPECT_EQ(fold.film()[pixel], before.at(pixel));
    for (std::size_t channel = 0; channel < kChannels; ++channel) {
      const std::size_t index = kWidePixels + (pixel * kChannels) + channel;
      EXPECT_EQ(fold.film()[index], before.at(index)) << "float " << index;
    }
  }

  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendFloats(fold, RenderNode(1), again.passes, WideZoneFloatsOf(again), once);
  ExpectFilm(fold, WideWeightedMean(std::vector<TestFilm>{left, right, again}));
}

// A film of a zone lost midway leaves the image as it was. Two films fold,
// one into each image tile. A third film, of the image tile 1, drops after
// its counts and the means of one pixel. The image and the passes folded are
// those from before. The films that fold after it, one into each image
// tile, give the image that they give without the lost one.
TEST(ProductFilmTest, AFilmOfAZoneLostMidwayLeavesTheImageAsItWas) {
  const TestFilm left =
      WideFilmOf(0, PassCount(2), {2.0F, 2.0F, 2.0F, 2.0F}, 5.0F);
  const TestFilm right =
      WideFilmOf(1, PassCount(4), {4.0F, 4.0F, 4.0F, 4.0F}, -1.0F);
  const std::vector<std::size_t> once = {16};
  ProductFilm fold = WideStarted();
  for (const TestFilm* film : {&left, &right}) {
    ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    SendFloats(fold, RenderNode(1), film->passes, WideZoneFloatsOf(*film),
               once);
  }
  const std::vector<float> before(fold.film().begin(), fold.film().end());
  const ZonePasses folded = fold.folded();

  const TestFilm lost =
      WideFilmOf(1, PassCount(8), {8.0F, 8.0F, 8.0F, 8.0F}, 100.0F);
  const std::vector<float> lost_floats = WideZoneFloatsOf(lost);
  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(
      fold.Begin(RenderNode(2), lost.passes, FilmFloatCount(16)).has_value());
  const auto part =
      fold.Fold(RenderNode(2), std::as_bytes(std::span(lost_floats).first(7)));
  ASSERT_TRUE(part.has_value());
  EXPECT_FALSE(*part);
  EXPECT_TRUE(std::ranges::equal(fold.film(), before));
  EXPECT_EQ(fold.Drop(RenderNode(2)), lost.passes);
  EXPECT_TRUE(std::ranges::equal(fold.film(), before));
  EXPECT_EQ(fold.folded(), folded);
  EXPECT_EQ(fold.films().Value(), 2U);

  const TestFilm next_left =
      WideFilmOf(0, PassCount(1), {1.0F, 1.0F, 1.0F, 1.0F}, -7.0F);
  const TestFilm next_right =
      WideFilmOf(1, PassCount(3), {3.0F, 3.0F, 3.0F, 3.0F}, 2.0F);
  for (const TestFilm* film : {&next_left, &next_right}) {
    ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    SendFloats(fold, RenderNode(1), film->passes, WideZoneFloatsOf(*film),
               once);
  }
  ExpectFilm(fold, WideWeightedMean(std::vector<TestFilm>{
                       left, right, next_left, next_right}));
}

// A product film reserves two films of the largest frame, and refuses a
// layout larger than that. 100 floats reserve 800 bytes. A layout of 101
// floats does not start.
TEST(ProductFilmTest, ReservesTwoFilmsOfTheLargestFrame) {
  auto fold = ProductFilm::Reserve(FilmFloatCount(100));
  ASSERT_TRUE(fold.has_value());
  EXPECT_EQ(fold->reserved_bytes(), base::quantity::BytesOf<float>(2U * 100U));
  FilmLayout layout = TwoPixels();
  EXPECT_TRUE(fold->Start(layout, PixelImageTiles()).has_value());
  EXPECT_EQ(fold->film().size(), kFloats);
  layout.floats = FilmFloatCount(101);
  EXPECT_FALSE(fold->Start(layout, PixelImageTiles()).has_value());
}

// A product film refuses image tiles that are not those of the layout's
// pixels: the image tiles of a window of three pixels, for a film of two.
TEST(ProductFilmTest, RefusesImageTilesOfAnotherWindow) {
  auto fold = ProductFilm::Reserve(kFilmFloats);
  ASSERT_TRUE(fold.has_value());
  const FilmImageTiles three({.first = {0, 0}, .end = {3, 1}}, {1, 1},
                             product::ImageTileOrder::kScanline);
  EXPECT_FALSE(fold->Start(TwoPixels(), three).has_value());
}

// A reservation larger than the memory can hold fails, and does not
// abort.
TEST(ProductFilmTest, AReservationBeyondMemoryFails) {
  EXPECT_FALSE(
      ProductFilm::Reserve(
          FilmFloatCount(std::numeric_limits<std::uint64_t>::max() / 2))
          .has_value());
}

}  // namespace
}  // namespace umbra::contract::film
