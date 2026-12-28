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
//
// Most films are of one zone, kImage, the whole image of the two pixels. The
// test of zones takes each pixel as an image tile of its own.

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
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

using ::umbra::contract::film::FilmLayout;
using ::umbra::contract::film::PassRanges;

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

// The passes of `ranges` in kImage.
ZonePasses InImage(const PassRanges& ranges) {
  return ZonePasses(kImage, ranges);
}

// The render node of id `id`.
base::identity::RenderNodeId RenderNode(std::uint32_t id) {
  return base::identity::RenderNodeId{id};
}

// The passes [first, end).
PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::PassIndex(first),
          .end = base::quantity::PassIndex(end)};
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

// A partial film. It holds the passes its means average, in each zone, and
// its floats: each pixel's count, then the means.
struct TestFilm {
  ZonePasses ranges;
  std::vector<float> floats;
};

// Returns a partial film whose pixels hold `counts` samples, and the passes
// of `ranges`. Its means start at `base`, and each float is 0.25 more than the
// one before. So the means differ from film to film and from float to float.
TestFilm FilmOf(ZonePasses ranges, std::array<float, kPixels> counts,
                float base) {
  TestFilm film{.ranges = std::move(ranges), .floats = {}};
  film.floats.assign(counts.begin(), counts.end());
  for (std::size_t index = 0; index < kPixels * kChannels; ++index) {
    film.floats.push_back(base + (0.25F * static_cast<float>(index)));
  }
  return film;
}

// Returns a partial film of kImage whose pixels hold `counts` samples.
TestFilm FilmOf(const PassRanges& ranges, std::array<float, kPixels> counts,
                float base) {
  return FilmOf(InImage(ranges), counts, base);
}

// Returns a partial film of kImage in which every pixel holds every pass of
// `ranges`.
TestFilm FilmOf(const PassRanges& ranges, float base) {
  const auto passes = static_cast<float>(ranges.passes().Value());
  return FilmOf(InImage(ranges), {passes, passes}, base);
}

// Sends `film` from render node `sender` into `fold`, once granted. Each
// chunk ends at the next float index of `ends`, and the last is the film's
// end. Expects every step to succeed.
void SendWhole(ProductFilm& fold, base::identity::RenderNodeId sender,
               const TestFilm& film, std::span<const std::size_t> ends) {
  ASSERT_TRUE(
      fold.Begin(sender, film.ranges, FilmFloatCount(film.floats.size()))
          .has_value());
  const std::span<const float> floats(film.floats);
  std::size_t first = 0;
  for (const std::size_t end : ends) {
    const auto whole =
        fold.Fold(sender, std::as_bytes(floats.subspan(first, end - first)));
    ASSERT_TRUE(whole.has_value()) << whole.error().message();
    EXPECT_EQ(*whole, end == floats.size());
    first = end;
  }
}

// Sends `film` whole, in one chunk.
void SendWhole(ProductFilm& fold, base::identity::RenderNodeId sender,
               const TestFilm& film) {
  const std::vector<std::size_t> ends = {kFloats};
  SendWhole(fold, sender, film, ends);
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
  EXPECT_TRUE(fold->Start(TwoPixels()).has_value());
  return *std::move(fold);
}

// Partial films fold to the mean weighted by counts, in any order and cut
// at any pixel. Three partial films fold in three orders, with chunks cut
// four ways. Each fold matches the weighted mean computed in double.
TEST(ProductFilmTest, FoldsInAnyOrderToTheMeanWeightedByCounts) {
  const std::vector<TestFilm> films = {
      FilmOf({Passes(0, 2)}, 1.0F),
      FilmOf({Passes(2, 3), Passes(9, 10)}, -3.0F),
      FilmOf({Passes(3, 9)}, 10.0F),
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
    EXPECT_EQ(fold.folded(), InImage(PassRanges({Passes(0, 10)})));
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
      FilmOf({Passes(0, 4)}, {4.0F, 1.0F}, 2.0F),
      FilmOf({Passes(4, 12)}, {7.0F, 8.0F}, -6.0F),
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
  const TestFilm film = FilmOf({Passes(0, 1)}, 1.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(fold.Begin(RenderNode(1), film.ranges, kFilmFloats).has_value());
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
  SendWhole(fold, RenderNode(1), FilmOf({Passes(0, 3)}, 1.0F));
  // The next frame's product film starts from no sample in either pixel.
  ASSERT_TRUE(fold.Start(TwoPixels()).has_value());
  const TestFilm next = FilmOf({Passes(0, 2)}, 5.0F);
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
  SendWhole(fold, RenderNode(1), FilmOf({Passes(0, 3)}, 1.0F));
  ASSERT_TRUE(fold.Start(TwoPixels()).has_value());
  EXPECT_TRUE(std::ranges::all_of(fold.film(),
                                  [](float value) { return value == 0.0F; }));
}

// A partial film cut short leaves the product film as it was, and returns
// its passes. Render node 2 drops after 5 of 8 floats. Render node 1 renders
// those passes again, and they fold once.
TEST(ProductFilmTest, AFilmCutShortLeavesTheFoldIntactAndItsPassesToRedo) {
  ProductFilm fold = Started();
  const TestFilm first = FilmOf({Passes(0, 4)}, 2.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), first);
  const std::vector<float> before(fold.film().begin(), fold.film().end());

  // Render node 2 sends part of its partial film, then its connection
  // drops.
  const TestFilm cut = FilmOf({Passes(4, 7)}, 50.0F);
  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(fold.Begin(RenderNode(2), cut.ranges, kFilmFloats).has_value());
  ASSERT_TRUE(
      fold.Fold(RenderNode(2), std::as_bytes(std::span(cut.floats).first(5)))
          .has_value());
  EXPECT_EQ(fold.Drop(RenderNode(2)), cut.ranges);

  EXPECT_EQ(fold.folded(), first.ranges);
  EXPECT_TRUE(std::ranges::equal(fold.film(), before));

  // Render node 1 renders those passes again, and they fold once.
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  const std::vector<std::size_t> ends = {2, 8};
  SendWhole(fold, RenderNode(1), cut, ends);
  EXPECT_EQ(fold.folded(), InImage(PassRanges({Passes(0, 7)})));
  ExpectFilm(fold, WeightedMean(std::vector<TestFilm>{first, cut}));
}

// The product film knows the passes of the film arriving from each render
// node, from its header until its last chunk folds or it drops. Render
// node 1's film of passes 0 to 2 arrives, then folds. Render node 2's film
// of passes 2 to 4 arrives, then drops.
TEST(ProductFilmTest, KnowsThePassesOfTheFilmArrivingFromARenderNode) {
  ProductFilm fold = Started();
  const TestFilm first = FilmOf({Passes(0, 2)}, 1.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(1)), ZonePasses());
  ASSERT_TRUE(fold.Begin(RenderNode(1), first.ranges, kFilmFloats).has_value());
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(1)), first.ranges);
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(2)), ZonePasses());
  ASSERT_TRUE(fold.Fold(RenderNode(1), std::as_bytes(std::span(first.floats)))
                  .has_value());
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(1)), ZonePasses());

  const TestFilm second = FilmOf({Passes(2, 4)}, 2.0F);
  ASSERT_EQ(fold.Ready(RenderNode(2)), ProductFilm::Answer::kSend);
  ASSERT_TRUE(
      fold.Begin(RenderNode(2), second.ranges, kFilmFloats).has_value());
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(2)), second.ranges);
  EXPECT_EQ(fold.Drop(RenderNode(2)), second.ranges);
  EXPECT_EQ(fold.ArrivingFrom(RenderNode(2)), ZonePasses());
}

// A product film resumed from a checkpoint folds the rest as one partial
// film of its passes. The checkpoint holds passes 0 to 5. A partial film of
// passes 5 to 8 folds to their weighted mean.
TEST(ProductFilmTest, TheRestFoldsIntoAResumedFilmAsOneFilmOfItsPasses) {
  ProductFilm fold = Started();
  const TestFilm checkpoint = FilmOf({Passes(0, 5)}, 4.0F);
  ASSERT_TRUE(fold.Resume(checkpoint.ranges, checkpoint.floats).has_value());
  EXPECT_EQ(fold.folded(), checkpoint.ranges);
  EXPECT_TRUE(std::ranges::equal(fold.film(), checkpoint.floats));
  EXPECT_EQ(fold.films().Value(), 0U);

  const TestFilm rest = FilmOf({Passes(5, 8)}, -1.0F);
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), rest);
  ExpectFilm(fold, WeightedMean(std::vector<TestFilm>{checkpoint, rest}));
}

// A resume refuses a film whose size differs from the layout's. The layout
// takes 8 floats, and the film has 4. Nothing folds.
TEST(ProductFilmTest, RefusesAResumedFilmOfAnotherSize) {
  ProductFilm fold = Started();
  const std::vector<float> short_film(4, 1.0F);
  EXPECT_FALSE(
      fold.Resume(InImage(PassRanges{Passes(0, 1)}), short_film).has_value());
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
  const TestFilm film = FilmOf({Passes(0, 1)}, 1.0F);
  EXPECT_FALSE(fold.Begin(RenderNode(3), film.ranges, kFilmFloats).has_value());
  ASSERT_TRUE(fold.Begin(RenderNode(1), film.ranges, kFilmFloats).has_value());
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

// The product film refuses a partial film that does not fold: one of
// another size, one that holds a pass folded already, or chunks beyond its
// floats.
TEST(ProductFilmTest, RefusesAFilmThatDoesNotFold) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  SendWhole(fold, RenderNode(1), FilmOf({Passes(0, 2)}, 1.0F));

  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  // The product film refuses a partial film of another size, or of a pass
  // folded already.
  EXPECT_FALSE(fold.Begin(RenderNode(1), InImage({Passes(2, 3)}),
                          kFilmFloats - FilmFloatCount(1))
                   .has_value());
  EXPECT_FALSE(fold.Begin(RenderNode(1), InImage({Passes(1, 3)}), kFilmFloats)
                   .has_value());
  // It refuses chunks beyond the partial film's floats.
  ASSERT_TRUE(fold.Begin(RenderNode(1), InImage({Passes(2, 3)}), kFilmFloats)
                  .has_value());
  const std::vector<float> beyond(kFloats + 1, 1.0F);
  EXPECT_FALSE(
      fold.Fold(RenderNode(1), std::as_bytes(std::span(beyond))).has_value());
}

// Films of different zones fold into one product film. Each pixel is an image
// tile of its own. The first film holds the passes 0 to 3 of pixel 0, the
// second those of pixel 1, and the third the passes 4 to 7 of pixel 0. A pixel
// outside a film's zone has a count of 0 in it. Each pixel ends at the mean of
// its own samples, and the product film holds the passes of each zone. A film
// whose zone overlaps them with a pass folded already does not begin.
TEST(ProductFilmTest, FoldsFilmsOfDifferentZonesAndPasses) {
  const std::vector<TestFilm> films = {
      FilmOf(ZonePasses(ZoneOf(0, 1), PassRanges{Passes(0, 4)}), {4.0F, 0.0F},
             1.0F),
      FilmOf(ZonePasses(ZoneOf(1, 2), PassRanges{Passes(0, 4)}), {0.0F, 4.0F},
             -2.0F),
      FilmOf(ZonePasses(ZoneOf(0, 1), PassRanges{Passes(4, 8)}), {4.0F, 0.0F},
             6.0F),
  };
  ProductFilm fold = Started();
  for (const TestFilm& film : films) {
    ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
    SendWhole(fold, RenderNode(1), film);
  }
  ZonePasses folded(ZoneOf(0, 1), PassRanges{Passes(0, 8)});
  folded.Add(ZoneOf(1, 2), PassRanges{Passes(0, 4)});
  EXPECT_EQ(fold.folded(), folded);
  EXPECT_EQ(fold.film()[0], 8.0F);
  EXPECT_EQ(fold.film()[1], 4.0F);
  ExpectFilm(fold, WeightedMean(films));

  ASSERT_EQ(fold.Ready(RenderNode(1)), ProductFilm::Answer::kSend);
  EXPECT_FALSE(fold.Begin(RenderNode(1),
                          ZonePasses(ZoneOf(1, 2), PassRanges{Passes(3, 5)}),
                          kFilmFloats)
                   .has_value());
  EXPECT_TRUE(fold.Begin(RenderNode(1),
                         ZonePasses(ZoneOf(1, 2), PassRanges{Passes(4, 5)}),
                         kFilmFloats)
                  .has_value());
}

// A product film reserves two films of the largest frame, and refuses a
// layout larger than that. 100 floats reserve 800 bytes. A layout of 101
// floats does not start.
TEST(ProductFilmTest, ReservesTwoFilmsOfTheLargestFrame) {
  auto fold = ProductFilm::Reserve(FilmFloatCount(100));
  ASSERT_TRUE(fold.has_value());
  EXPECT_EQ(fold->reserved_bytes(), base::quantity::BytesOf<float>(2U * 100U));
  FilmLayout layout = TwoPixels();
  EXPECT_TRUE(fold->Start(layout).has_value());
  EXPECT_EQ(fold->film().size(), kFloats);
  layout.floats = FilmFloatCount(101);
  EXPECT_FALSE(fold->Start(layout).has_value());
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
