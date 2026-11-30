// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the merge of a distributed render's films (see
// include/umbra/remote/films.h). The merge is right when it gives the mean
// of every sample, each film weighted by its passes, when a film of no pass
// is left out, and when it takes the films in the order of their session
// ids whatever order they arrived in: float32 rounds each step of a merge,
// so only a fixed order gives the same workers' films the same bits from
// one run to the next.

#include "umbra/remote/films.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"

namespace umbra::remote {
namespace {

// A film of one plane of `floats` values, one channel each.
device::FilmLayout OnePlane(std::uint64_t floats) {
  device::FilmLayout layout;
  layout.storage.at(0) = {
      .offset = 0,
      .channels = 1,
      .source = device::VarSource::kColor,
  };
  layout.count = 1;
  layout.floats = floats;
  return layout;
}

// The bits of `values`, so that two merges compare exactly.
std::vector<std::uint32_t> BitsOf(std::span<const float> values) {
  std::vector<std::uint32_t> bits;
  for (const float value : values) {
    bits.push_back(std::bit_cast<std::uint32_t>(value));
  }
  return bits;
}

// The merge of `films` as they come, laid out as `layout`.
std::vector<float> Merged(std::vector<SessionFilm> films,
                          const device::FilmLayout& layout) {
  std::vector<float> into(static_cast<std::size_t>(layout.floats));
  MergeInSessionOrder(films, layout, into);
  return into;
}

TEST(MergeInSessionOrderTest, WeighsEachFilmByItsPasses) {
  const device::FilmLayout layout = OnePlane(1);
  const std::array<float, 1> first = {1.0F};
  const std::array<float, 1> second = {4.0F};
  const std::array<float, 1> third = {7.0F};
  std::vector<float> into(1);

  const std::uint64_t passes = MergeInSessionOrder(
      std::vector<SessionFilm>{
          {.session = 2, .film = {.means = second, .passes = 2}},
          {.session = 3, .film = {.means = third, .passes = 1}},
          {.session = 1, .film = {.means = first, .passes = 1}},
      },
      layout, into);

  // (1·1 + 4·2 + 7·1) / 4.
  EXPECT_EQ(passes, 4U);
  EXPECT_EQ(into.at(0), 4.0F);
}

TEST(MergeInSessionOrderTest, LeavesOutAFilmOfNoPass) {
  const device::FilmLayout layout = OnePlane(1);
  const std::array<float, 1> rendered = {3.0F};
  const std::array<float, 1> meaningless = {1000.0F};
  std::vector<float> into(1);

  const std::uint64_t passes = MergeInSessionOrder(
      std::vector<SessionFilm>{
          {.session = 1, .film = {.means = meaningless, .passes = 0}},
          {.session = 2, .film = {.means = rendered, .passes = 5}},
      },
      layout, into);

  EXPECT_EQ(passes, 5U);
  EXPECT_EQ(into.at(0), 3.0F);
}

TEST(MergeInSessionOrderTest, LeavesTheFilmAsItWasWhenNothingRendered) {
  const device::FilmLayout layout = OnePlane(1);
  const std::array<float, 1> meaningless = {1000.0F};
  std::vector<float> into = {-1.0F};

  const std::uint64_t passes = MergeInSessionOrder(
      std::vector<SessionFilm>{
          {.session = 1, .film = {.means = meaningless, .passes = 0}},
      },
      layout, into);

  EXPECT_EQ(passes, 0U);
  EXPECT_EQ(into.at(0), -1.0F);
}

// Films whose merges round differently in different orders: pixels of
// values with no short binary expansion, and passes that divide nothing.
class RoundingFilms : public ::testing::Test {
 protected:
  // The pixels of each film.
  static constexpr std::uint64_t kPixels = 4096;

  RoundingFilms() {
    // A fixed linear congruential sequence: the same values every run. The
    // step is taken in 64 bits and reduced modulo 2^32 explicitly, so it
    // never wraps an unsigned integer.
    std::uint32_t state = 12345;
    for (std::vector<float>& means : means_) {
      means.resize(kPixels);
      for (float& mean : means) {
        const std::uint64_t step =
            (std::uint64_t{state} * 1664525U) + 1013904223U;
        state = static_cast<std::uint32_t>(step & 0xFFFFFFFFU);
        mean = static_cast<float>(state >> 8U) / 65536.0F;
      }
    }
  }

  // Film `index` of `means_`, as session `index` + 1's.
  [[nodiscard]] SessionFilm Film(std::size_t index) const {
    return {
        .session = static_cast<std::uint32_t>(index + 1),
        .film = {.means = means_.at(index), .passes = kPasses.at(index)},
    };
  }

  // The merge of the films folded one by one in `order`, as indices.
  [[nodiscard]] std::vector<float> Folded(
      std::span<const std::size_t> order) const {
    std::vector<float> into(kPixels);
    const device::FilmLayout layout = OnePlane(kPixels);
    const std::array<device::FilmVar, 1> vars = {
        device::FilmVar{
            .source = device::VarSource::kColor,
            .pixels = into,
            .channels = 1,
        },
    };
    std::uint64_t merged = 0;
    for (const std::size_t index : order) {
      merged += device::MergeFilm(Film(index).film, merged, layout, vars);
    }
    return into;
  }

  // The orders the films can arrive in: every permutation of the three.
  static constexpr std::array<std::array<std::size_t, 3>, 6> kArrivals = {
      {
          {0, 1, 2},
          {0, 2, 1},
          {1, 0, 2},
          {1, 2, 0},
          {2, 0, 1},
          {2, 1, 0},
      },
  };

 private:
  // Each film's passes.
  static constexpr std::array<std::uint64_t, 3> kPasses = {3, 7, 5};
  // Each film's means.
  std::array<std::vector<float>, 3> means_;
};

TEST_F(RoundingFilms, MergesInAscendingSessionOrderWhateverTheArrival) {
  const device::FilmLayout layout = OnePlane(kPixels);
  const std::array<std::size_t, 3> ascending = {0, 1, 2};
  const std::array<std::size_t, 3> descending = {2, 1, 0};
  // The test only tells orders apart if they round differently.
  ASSERT_NE(BitsOf(Folded(ascending)), BitsOf(Folded(descending)));

  for (const std::array<std::size_t, 3>& arrival : kArrivals) {
    std::vector<SessionFilm> films;
    films.reserve(arrival.size());
    for (const std::size_t index : arrival) {
      films.push_back(Film(index));
    }
    EXPECT_EQ(BitsOf(Merged(films, layout)), BitsOf(Folded(ascending)))
        << "arrival " << arrival.at(0) << arrival.at(1) << arrival.at(2);
  }
}

}  // namespace
}  // namespace umbra::remote
