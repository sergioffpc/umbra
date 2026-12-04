// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the coordinator's double-buffered fold of a product's partial
// films (include/umbra/coordinator/film_fold.h): films folded chunk by
// chunk, in any order and cut anywhere, give the mean of their values
// weighted by their passes; a film cut short leaves the film folded so far
// as it was, and gives back its passes to render again, so that every pass
// is folded once; and a render node may send a film of the product only
// when no other film of it is arriving, the others waiting in the order
// they asked.

#include "umbra/coordinator/film_fold.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::coordinator {
namespace {

using ::umbra::device::PassBatch;
using ::umbra::device::PassRanges;

// A partial film: the passes its means average, and the means.
struct TestFilm {
  PassRanges ranges;
  std::vector<float> means;
};

// Six floats, a film of two pixels of three channels, whose values differ
// from film to film and from float to float.
TestFilm FilmOf(PassRanges ranges, float base) {
  TestFilm film{.ranges = std::move(ranges), .means = {}};
  for (int index = 0; index < 6; ++index) {
    film.means.push_back(base + (0.25F * static_cast<float>(index)));
  }
  return film;
}

// Sends `film` from render node `sender` into `fold`, once authorized, in
// chunks of `chunk_floats` floats; expects every step to succeed.
void SendWhole(FilmFold& fold, std::uint32_t sender, const TestFilm& film,
               std::size_t chunk_floats) {
  ASSERT_TRUE(fold.Begin(sender, film.ranges, film.means.size()).has_value());
  const std::span<const float> means(film.means);
  for (std::size_t first = 0; first < means.size(); first += chunk_floats) {
    const auto chunk =
        means.subspan(first, std::min(chunk_floats, means.size() - first));
    const auto whole = fold.Fold(sender, std::as_bytes(chunk));
    ASSERT_TRUE(whole.has_value()) << whole.error().message();
    EXPECT_EQ(*whole, first + chunk.size() == means.size());
  }
}

// The mean of `films`' values at each float, weighted by their passes,
// computed in double: the mean of every pass's samples.
std::vector<double> WeightedMean(std::span<const TestFilm> films) {
  std::vector<double> sums(6, 0.0);
  double passes = 0.0;
  for (const TestFilm& film : films) {
    const auto weight = static_cast<double>(film.ranges.passes());
    for (std::size_t index = 0; index < sums.size(); ++index) {
      sums.at(index) += weight * static_cast<double>(film.means.at(index));
    }
    passes += weight;
  }
  for (double& sum : sums) {
    sum /= passes;
  }
  return sums;
}

TEST(FilmFoldTest, FoldsInAnyOrderToTheMeanWeightedByPasses) {
  const std::vector<TestFilm> films = {
      FilmOf({{.first = 0, .end = 2}}, 1.0F),
      FilmOf({{.first = 2, .end = 3}, {.first = 9, .end = 10}}, -3.0F),
      FilmOf({{.first = 3, .end = 9}}, 10.0F),
  };
  const std::vector<double> expected = WeightedMean(films);
  const std::vector<std::vector<std::size_t>> orders = {
      {0, 1, 2}, {2, 1, 0}, {1, 2, 0}};
  for (const auto& order : orders) {
    auto fold = FilmFold::Reserve(6);
    ASSERT_TRUE(fold.has_value()) << fold.error().message();
    ASSERT_TRUE(fold->Start(6).has_value());
    std::size_t chunk = 1;
    for (const std::size_t index : order) {
      ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
      SendWhole(*fold, 1, films.at(index), chunk);
      chunk += 2;
    }
    EXPECT_EQ(fold->folded(), PassRanges({{.first = 0, .end = 10}}));
    EXPECT_EQ(fold->films(), 3U);
    ASSERT_EQ(fold->film().size(), expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
      EXPECT_NEAR(static_cast<double>(fold->film()[index]), expected.at(index),
                  1e-5)
          << "float " << index;
    }
  }
}

TEST(FilmFoldTest, AFilmCutShortLeavesTheFoldIntactAndItsPassesToRedo) {
  auto fold = FilmFold::Reserve(6);
  ASSERT_TRUE(fold.has_value());
  ASSERT_TRUE(fold->Start(6).has_value());
  const TestFilm first = FilmOf({{.first = 0, .end = 4}}, 2.0F);
  ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
  SendWhole(*fold, 1, first, 6);
  const std::vector<float> before(fold->film().begin(), fold->film().end());

  // Render node 2 sends half its film, then its connection drops.
  const TestFilm cut = FilmOf({{.first = 4, .end = 7}}, 50.0F);
  ASSERT_EQ(fold->Ready(2), FilmFold::Answer::kSend);
  ASSERT_TRUE(fold->Begin(2, cut.ranges, 6).has_value());
  ASSERT_TRUE(
      fold->Fold(2, std::as_bytes(std::span(cut.means).first(3))).has_value());
  EXPECT_EQ(fold->Drop(2), cut.ranges);

  EXPECT_EQ(fold->folded(), first.ranges);
  EXPECT_TRUE(std::ranges::equal(fold->film(), before));

  // Its passes, rendered again by render node 1, fold once.
  ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
  SendWhole(*fold, 1, cut, 4);
  EXPECT_EQ(fold->folded(), PassRanges({{.first = 0, .end = 7}}));
  const std::vector<double> expected =
      WeightedMean(std::vector<TestFilm>{first, cut});
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_NEAR(static_cast<double>(fold->film()[index]), expected.at(index),
                1e-5);
  }
}

TEST(FilmFoldTest, AResumedFilmFoldsTheRestAsOneFilmOfItsPasses) {
  auto fold = FilmFold::Reserve(6);
  ASSERT_TRUE(fold.has_value());
  ASSERT_TRUE(fold->Start(6).has_value());
  const TestFilm checkpoint = FilmOf({{.first = 0, .end = 5}}, 4.0F);
  ASSERT_TRUE(fold->Resume(checkpoint.ranges, checkpoint.means).has_value());
  EXPECT_EQ(fold->folded(), checkpoint.ranges);
  EXPECT_TRUE(std::ranges::equal(fold->film(), checkpoint.means));
  EXPECT_EQ(fold->films(), 0U);

  const TestFilm rest = FilmOf({{.first = 5, .end = 8}}, -1.0F);
  ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
  SendWhole(*fold, 1, rest, 6);
  const std::vector<double> expected =
      WeightedMean(std::vector<TestFilm>{checkpoint, rest});
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_NEAR(static_cast<double>(fold->film()[index]), expected.at(index),
                1e-5);
  }
}

TEST(FilmFoldTest, RefusesAResumedFilmOfAnotherSize) {
  auto fold = FilmFold::Reserve(6);
  ASSERT_TRUE(fold.has_value());
  ASSERT_TRUE(fold->Start(6).has_value());
  const std::vector<float> short_film(4, 1.0F);
  EXPECT_FALSE(
      fold->Resume(PassRanges{{.first = 0, .end = 1}}, short_film).has_value());
  EXPECT_EQ(fold->folded(), PassRanges());
}

TEST(FilmFoldTest, AuthorizesOneFilmAtATimeInTheOrderAsked) {
  auto fold = FilmFold::Reserve(6);
  ASSERT_TRUE(fold.has_value());
  ASSERT_TRUE(fold->Start(6).has_value());
  EXPECT_FALSE(fold->Granted().has_value());

  ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
  EXPECT_EQ(fold->Ready(3), FilmFold::Answer::kWait);
  EXPECT_EQ(fold->Ready(2), FilmFold::Answer::kWait);
  EXPECT_EQ(fold->Granted(), 1U);

  // No other film begins while render node 1's is arriving.
  const TestFilm film = FilmOf({{.first = 0, .end = 1}}, 1.0F);
  EXPECT_FALSE(fold->Begin(3, film.ranges, 6).has_value());
  ASSERT_TRUE(fold->Begin(1, film.ranges, 6).has_value());
  ASSERT_TRUE(
      fold->Fold(1, std::as_bytes(std::span(film.means).first(2))).has_value());
  // Nor a second film of render node 1's own.
  EXPECT_EQ(fold->Ready(1), FilmFold::Answer::kWait);
  EXPECT_FALSE(fold->GrantNext().has_value());
  const auto whole =
      fold->Fold(1, std::as_bytes(std::span(film.means).subspan(2)));
  ASSERT_TRUE(whole.has_value());
  EXPECT_TRUE(*whole);

  // Then the others, in the order they asked; one that drops is skipped.
  EXPECT_EQ(fold->GrantNext(), 3U);
  EXPECT_EQ(fold->Drop(3), PassRanges());
  EXPECT_EQ(fold->GrantNext(), 2U);
  EXPECT_EQ(fold->Granted(), 2U);
  EXPECT_EQ(fold->Drop(2), PassRanges());
  EXPECT_EQ(fold->GrantNext(), 1U);
}

TEST(FilmFoldTest, RefusesAFilmThatDoesNotFold) {
  auto fold = FilmFold::Reserve(6);
  ASSERT_TRUE(fold.has_value());
  ASSERT_TRUE(fold->Start(6).has_value());
  ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
  SendWhole(*fold, 1, FilmOf({{.first = 0, .end = 2}}, 1.0F), 6);

  ASSERT_EQ(fold->Ready(1), FilmFold::Answer::kSend);
  // Of another size, or of a pass folded already.
  EXPECT_FALSE(fold->Begin(1, {{.first = 2, .end = 3}}, 5).has_value());
  EXPECT_FALSE(fold->Begin(1, {{.first = 1, .end = 3}}, 6).has_value());
  // Chunks beyond its floats.
  ASSERT_TRUE(fold->Begin(1, {{.first = 2, .end = 3}}, 6).has_value());
  const std::vector<float> seven(7, 1.0F);
  EXPECT_FALSE(fold->Fold(1, std::as_bytes(std::span(seven))).has_value());
}

TEST(FilmFoldTest, ReservesTwoFilmsOfTheLargestFrame) {
  auto fold = FilmFold::Reserve(100);
  ASSERT_TRUE(fold.has_value());
  EXPECT_EQ(fold->reserved_bytes(), 2U * 100U * sizeof(float));
  EXPECT_TRUE(fold->Start(40).has_value());
  EXPECT_EQ(fold->film().size(), 40U);
  EXPECT_FALSE(fold->Start(101).has_value());
}

TEST(FilmFoldTest, AReservationBeyondMemoryFails) {
  EXPECT_FALSE(FilmFold::Reserve(std::numeric_limits<std::uint64_t>::max() / 2)
                   .has_value());
}

}  // namespace
}  // namespace umbra::coordinator
