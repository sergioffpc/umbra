// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the product film, the coordinator's double-buffered fold of a
// product's partial films (include/umbra/coordinator/product_film.h): films
// folded chunk by chunk, in any order and cut at any pixel, give at each pixel
// the mean of their values weighted by their counts of that pixel, which is the
// mean of every sample, even where the pixels of one film hold different
// counts; a chunk that ends within a pixel is refused; a film cut short leaves
// the film folded so far as it was, and gives back its passes to render again,
// so that every pass is folded once; and a render node may send a film of
// the product only when no other film of it is arriving, the others waiting
// in the order they asked.

#include "umbra/coordinator/product_film.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "umbra/device/film_layout.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::coordinator {
namespace {

using ::umbra::device::FilmLayout;
using ::umbra::device::PassRanges;

// The pixels of the films, and the channels of their one var.
constexpr std::size_t kPixels = 2;
constexpr std::uint32_t kChannels = 3;
// The floats of a film: the count plane's, then the var's.
constexpr std::size_t kFloats = kPixels + (kPixels * kChannels);

// The layout of a film of kPixels pixels whose one var has kChannels
// channels: its count plane, then the var's plane.
FilmLayout TwoPixels() {
  FilmLayout layout;
  layout.storage.at(0) = {.offset = kPixels, .channels = kChannels};
  layout.count = 1;
  layout.pixels = kPixels;
  layout.floats = kFloats;
  return layout;
}

// A partial film: the passes its means average, and its floats, each
// pixel's count then the means.
struct TestFilm {
  PassRanges ranges;
  std::vector<float> floats;
};

// A film whose pixels hold the samples of `counts`, and whose means differ
// from film to film and from float to float.
TestFilm FilmOf(PassRanges ranges, std::array<float, kPixels> counts,
                float base) {
  TestFilm film{.ranges = std::move(ranges), .floats = {}};
  film.floats.assign(counts.begin(), counts.end());
  for (std::size_t index = 0; index < kPixels * kChannels; ++index) {
    film.floats.push_back(base + (0.25F * static_cast<float>(index)));
  }
  return film;
}

// A film every pixel of which holds every pass of `ranges`.
TestFilm FilmOf(const PassRanges& ranges, float base) {
  const auto passes = static_cast<float>(ranges.passes());
  return FilmOf(ranges, {passes, passes}, base);
}

// Sends `film` from render node `sender` into `fold`, once authorized, in
// chunks that end at the floats of `ends`, the last the film's end; expects
// every step to succeed.
void SendWhole(ProductFilm& fold, std::uint32_t sender, const TestFilm& film,
               std::span<const std::size_t> ends) {
  ASSERT_TRUE(fold.Begin(sender, film.ranges, film.floats.size()).has_value());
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

// Sends `film` in one chunk.
void SendWhole(ProductFilm& fold, std::uint32_t sender, const TestFilm& film) {
  const std::vector<std::size_t> ends = {kFloats};
  SendWhole(fold, sender, film, ends);
}

// The sum of `films`' counts of each pixel, then the mean of their values
// at each float of the var, each weighted by its film's count of the
// float's pixel, computed in double: the mean of every sample of the pixel.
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

// Expects `fold`'s film to be `expected`.
void ExpectFilm(const ProductFilm& fold, const std::vector<double>& expected) {
  ASSERT_EQ(fold.film().size(), expected.size());
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_NEAR(static_cast<double>(fold.film()[index]), expected.at(index),
                1e-5)
        << "float " << index;
  }
}

// A fold of two films of TwoPixels, started.
ProductFilm Started() {
  auto fold = ProductFilm::Reserve(kFloats);
  EXPECT_TRUE(fold.has_value());
  EXPECT_TRUE(fold->Start(TwoPixels()).has_value());
  return *std::move(fold);
}

TEST(ProductFilmTest, FoldsInAnyOrderToTheMeanWeightedByCounts) {
  const std::vector<TestFilm> films = {
      FilmOf({{.first = 0, .end = 2}}, 1.0F),
      FilmOf({{.first = 2, .end = 3}, {.first = 9, .end = 10}}, -3.0F),
      FilmOf({{.first = 3, .end = 9}}, 10.0F),
  };
  const std::vector<double> expected = WeightedMean(films);
  const std::vector<std::vector<std::size_t>> orders = {
      {0, 1, 2}, {2, 1, 0}, {1, 2, 0}};
  // Cut at every pixel, at the planes' ends, and whole.
  const std::vector<std::vector<std::size_t>> cuts = {
      {1, 2, 5, 8}, {2, 8}, {5, 8}, {8}};
  for (const auto& order : orders) {
    ProductFilm fold = Started();
    std::size_t cut = 0;
    for (const std::size_t index : order) {
      ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
      SendWhole(fold, 1, films.at(index), cuts.at(cut % cuts.size()));
      ++cut;
    }
    EXPECT_EQ(fold.folded(), PassRanges({{.first = 0, .end = 10}}));
    EXPECT_EQ(fold.films(), 3U);
    ExpectFilm(fold, expected);
  }
}

TEST(ProductFilmTest, WeighsEachPixelByItsOwnCount) {
  // The first film's second pixel holds 1 sample, the second film's first
  // pixel 7: each pixel's mean is that of its own samples, and its count
  // their sum, whatever the films' passes.
  const std::vector<TestFilm> films = {
      FilmOf({{.first = 0, .end = 4}}, {4.0F, 1.0F}, 2.0F),
      FilmOf({{.first = 4, .end = 12}}, {7.0F, 8.0F}, -6.0F),
  };
  ProductFilm fold = Started();
  for (const TestFilm& film : films) {
    ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
    SendWhole(fold, 1, film);
  }
  EXPECT_EQ(fold.film()[0], 11.0F);
  EXPECT_EQ(fold.film()[1], 9.0F);
  // Pixel 0's first channel: (4·2 + 7·(−6)) / 11; pixel 1's: (1·2.75 +
  // 8·(−5.25)) / 9.
  EXPECT_NEAR(fold.film()[2], ((4.0 * 2.0) + (7.0 * -6.0)) / 11.0, 1e-5);
  EXPECT_NEAR(fold.film()[5], ((1.0 * 2.75) + (8.0 * -5.25)) / 9.0, 1e-5);
  ExpectFilm(fold, WeightedMean(films));
}

TEST(ProductFilmTest, RefusesAChunkThatEndsWithinAPixel) {
  ProductFilm fold = Started();
  const TestFilm film = FilmOf({{.first = 0, .end = 1}}, 1.0F);
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  ASSERT_TRUE(fold.Begin(1, film.ranges, kFloats).has_value());
  const std::span<const float> floats(film.floats);
  // The counts, then a chunk that ends on the var's second channel.
  ASSERT_TRUE(fold.Fold(1, std::as_bytes(floats.first(2))).has_value());
  EXPECT_FALSE(fold.Fold(1, std::as_bytes(floats.subspan(2, 2))).has_value());
  // Or within a float.
  EXPECT_FALSE(
      fold.Fold(1, std::as_bytes(floats.subspan(2, 3)).first(10)).has_value());
  // The pixel whole folds.
  EXPECT_TRUE(fold.Fold(1, std::as_bytes(floats.subspan(2, 3))).has_value());
}

TEST(ProductFilmTest, StartsEveryPixelAtNoSample) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  SendWhole(fold, 1, FilmOf({{.first = 0, .end = 3}}, 1.0F));
  // The next frame's film starts from no sample in either pixel.
  ASSERT_TRUE(fold.Start(TwoPixels()).has_value());
  const TestFilm next = FilmOf({{.first = 0, .end = 2}}, 5.0F);
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  SendWhole(fold, 1, next);
  EXPECT_TRUE(std::ranges::equal(fold.film(), next.floats));
}

TEST(ProductFilmTest, AFilmCutShortLeavesTheFoldIntactAndItsPassesToRedo) {
  ProductFilm fold = Started();
  const TestFilm first = FilmOf({{.first = 0, .end = 4}}, 2.0F);
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  SendWhole(fold, 1, first);
  const std::vector<float> before(fold.film().begin(), fold.film().end());

  // Render node 2 sends half its film, then its connection drops.
  const TestFilm cut = FilmOf({{.first = 4, .end = 7}}, 50.0F);
  ASSERT_EQ(fold.Ready(2), ProductFilm::Answer::kSend);
  ASSERT_TRUE(fold.Begin(2, cut.ranges, kFloats).has_value());
  ASSERT_TRUE(
      fold.Fold(2, std::as_bytes(std::span(cut.floats).first(5))).has_value());
  EXPECT_EQ(fold.Drop(2), cut.ranges);

  EXPECT_EQ(fold.folded(), first.ranges);
  EXPECT_TRUE(std::ranges::equal(fold.film(), before));

  // Its passes, rendered again by render node 1, fold once.
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  const std::vector<std::size_t> ends = {2, 8};
  SendWhole(fold, 1, cut, ends);
  EXPECT_EQ(fold.folded(), PassRanges({{.first = 0, .end = 7}}));
  ExpectFilm(fold, WeightedMean(std::vector<TestFilm>{first, cut}));
}

TEST(ProductFilmTest, TheRestFoldsIntoAResumedFilmAsOneFilmOfItsPasses) {
  ProductFilm fold = Started();
  const TestFilm checkpoint = FilmOf({{.first = 0, .end = 5}}, 4.0F);
  ASSERT_TRUE(fold.Resume(checkpoint.ranges, checkpoint.floats).has_value());
  EXPECT_EQ(fold.folded(), checkpoint.ranges);
  EXPECT_TRUE(std::ranges::equal(fold.film(), checkpoint.floats));
  EXPECT_EQ(fold.films(), 0U);

  const TestFilm rest = FilmOf({{.first = 5, .end = 8}}, -1.0F);
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  SendWhole(fold, 1, rest);
  ExpectFilm(fold, WeightedMean(std::vector<TestFilm>{checkpoint, rest}));
}

TEST(ProductFilmTest, RefusesAResumedFilmOfAnotherSize) {
  ProductFilm fold = Started();
  const std::vector<float> short_film(4, 1.0F);
  EXPECT_FALSE(
      fold.Resume(PassRanges{{.first = 0, .end = 1}}, short_film).has_value());
  EXPECT_EQ(fold.folded(), PassRanges());
}

TEST(ProductFilmTest, AuthorizesOneFilmAtATimeInTheOrderAsked) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  EXPECT_EQ(fold.Ready(3), ProductFilm::Answer::kWait);
  EXPECT_EQ(fold.Ready(2), ProductFilm::Answer::kWait);

  // No other film begins while render node 1's is arriving.
  const TestFilm film = FilmOf({{.first = 0, .end = 1}}, 1.0F);
  EXPECT_FALSE(fold.Begin(3, film.ranges, kFloats).has_value());
  ASSERT_TRUE(fold.Begin(1, film.ranges, kFloats).has_value());
  ASSERT_TRUE(
      fold.Fold(1, std::as_bytes(std::span(film.floats).first(2))).has_value());
  // Nor a second film of render node 1's own.
  EXPECT_EQ(fold.Ready(1), ProductFilm::Answer::kWait);
  EXPECT_FALSE(fold.GrantNext().has_value());
  const auto whole =
      fold.Fold(1, std::as_bytes(std::span(film.floats).subspan(2)));
  ASSERT_TRUE(whole.has_value());
  EXPECT_TRUE(*whole);

  // Then the others, in the order they asked; one that drops is skipped.
  EXPECT_EQ(fold.GrantNext(), 3U);
  EXPECT_EQ(fold.Drop(3), PassRanges());
  EXPECT_EQ(fold.GrantNext(), 2U);
  EXPECT_EQ(fold.Drop(2), PassRanges());
  EXPECT_EQ(fold.GrantNext(), 1U);
}

TEST(ProductFilmTest, RefusesAFilmThatDoesNotFold) {
  ProductFilm fold = Started();
  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  SendWhole(fold, 1, FilmOf({{.first = 0, .end = 2}}, 1.0F));

  ASSERT_EQ(fold.Ready(1), ProductFilm::Answer::kSend);
  // Of another size, or of a pass folded already.
  EXPECT_FALSE(
      fold.Begin(1, {{.first = 2, .end = 3}}, kFloats - 1).has_value());
  EXPECT_FALSE(fold.Begin(1, {{.first = 1, .end = 3}}, kFloats).has_value());
  // Chunks beyond its floats.
  ASSERT_TRUE(fold.Begin(1, {{.first = 2, .end = 3}}, kFloats).has_value());
  const std::vector<float> beyond(kFloats + 1, 1.0F);
  EXPECT_FALSE(fold.Fold(1, std::as_bytes(std::span(beyond))).has_value());
}

TEST(ProductFilmTest, ReservesTwoFilmsOfTheLargestFrame) {
  auto fold = ProductFilm::Reserve(100);
  ASSERT_TRUE(fold.has_value());
  EXPECT_EQ(fold->reserved_bytes(), 2U * 100U * sizeof(float));
  FilmLayout layout = TwoPixels();
  EXPECT_TRUE(fold->Start(layout).has_value());
  EXPECT_EQ(fold->film().size(), kFloats);
  layout.floats = 101;
  EXPECT_FALSE(fold->Start(layout).has_value());
}

TEST(ProductFilmTest, AReservationBeyondMemoryFails) {
  EXPECT_FALSE(
      ProductFilm::Reserve(std::numeric_limits<std::uint64_t>::max() / 2)
          .has_value());
}

}  // namespace
}  // namespace umbra::coordinator
