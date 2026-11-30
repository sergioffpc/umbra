// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of device names, of the pass counter devices share and of the merge
// of their films (see include/umbra/device/device.h). The counter balances
// devices only if every pass is taken exactly once, in batches, whatever the
// batch size, and a product renders exactly its samples per pixel only if
// the last batch is cut there; the render stops at the first failure. The
// merge is right when each value is the mean of the films' means weighted by
// their passes, which is the mean of every sample, when a device that
// rendered nothing is left out, and when the films are taken in a fixed
// order, so the same counts give the same bits.

#include "umbra/device/device.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"

namespace umbra::device {
namespace {

// The batches a loop took, each as its first pass and the pass after its
// last.
using Batches = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// The batches of `size` a loop over `passes` takes.
Batches TakeAll(PassCounter& passes, std::uint32_t size) {
  Batches batches;
  BatchLog unrecorded;
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(size, unrecorded, [&](PassBatch batch) {
        batches.emplace_back(batch.first, batch.end);
        return std::expected<void, std::string>();
      });
  EXPECT_TRUE(rendered.has_value());
  return batches;
}

TEST(DeviceNameTest, NamesACpuDeviceByItsNumaNode) {
  EXPECT_EQ(DeviceName(DeviceKind::kCpu, 1), "cpu1");
}

TEST(DeviceNameTest, NamesAGpuDeviceByItsOrdinal) {
  EXPECT_EQ(DeviceName(DeviceKind::kGpu, 0), "gpu0");
}

// Batches of 4 over 10 passes are [0, 4), [4, 8) then [8, 10): each pass
// once, the last batch cut at the samples per pixel, and every pass taken.
TEST(PassCounterTest, CutsTheLastBatchAtTheSamplesPerPixel) {
  PassCounter passes(10);

  EXPECT_EQ(TakeAll(passes, 4), (Batches{{0, 4}, {4, 8}, {8, 10}}));
  EXPECT_EQ(passes.taken(), 10U);
}

TEST(PassCounterTest, TakesWholeBatchesWhenTheyDivideTheSamples) {
  PassCounter passes(8);

  EXPECT_EQ(TakeAll(passes, 4), (Batches{{0, 4}, {4, 8}}));
  EXPECT_EQ(passes.taken(), 8U);
}

// A batch larger than the product is cut to it: one batch of every pass.
TEST(PassCounterTest, CutsABatchLargerThanTheProduct) {
  PassCounter passes(3);

  EXPECT_EQ(TakeAll(passes, 16), (Batches{{0, 3}}));
}

// A product renders one sample at least, as a pixel needs one to have a
// value.
TEST(PassCounterTest, CountsOnePassAtLeast) {
  PassCounter passes(0);

  EXPECT_EQ(passes.count(), 1U);
  EXPECT_EQ(TakeAll(passes, 4), (Batches{{0, 1}}));
}

// Once exhausted, the counter hands out nothing, however often it is asked.
TEST(PassCounterTest, TakesNothingOnceExhausted) {
  PassCounter passes(2);
  static_cast<void>(passes.Take(2));

  EXPECT_TRUE(passes.Take(2).IsEmpty());
  EXPECT_TRUE(passes.Take(2).IsEmpty());
  EXPECT_EQ(passes.taken(), 2U);
}

// Devices of different batch sizes, each on a thread of its own, render
// every pass exactly once between them.
TEST(PassCounterTest, GivesEachPassToOneDevice) {
  constexpr std::uint32_t kSamples = 1000;
  PassCounter passes(kSamples);
  Batches first;
  Batches second;

  {
    const std::jthread one([&] { first = TakeAll(passes, 3); });
    const std::jthread other([&] { second = TakeAll(passes, 16); });
  }

  std::vector<int> taken(kSamples);
  for (const Batches* batches : {&first, &second}) {
    for (const auto& [begin, end] : *batches) {
      for (std::uint32_t pass = begin; pass < end; ++pass) {
        ++taken.at(pass);
      }
    }
  }
  EXPECT_EQ(std::vector<int>(kSamples, 1), taken);
}

// The batch after the failing one is never taken.
TEST(PassCounterTest, StopsAtTheFirstBatchItFailsToRender) {
  PassCounter passes(3);
  Batches batches;
  BatchLog unrecorded;

  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(1, unrecorded, [&](PassBatch batch) {
        batches.emplace_back(batch.first, batch.end);
        return batch.first == 1 ? std::expected<void, std::string>(
                                      std::unexpected("pass 1 failed"))
                                : std::expected<void, std::string>();
      });

  ASSERT_FALSE(rendered.has_value());
  EXPECT_EQ(rendered.error(), "pass 1 failed");
  EXPECT_EQ(batches, (Batches{{0, 1}, {1, 2}}));
}

// The layout of one 2-channel plane over a window of 2 × 1 pixels: 4 floats.
FilmLayout TwoPixels() {
  FilmLayout layout;
  layout.storage.at(0) = {
      .offset = 0,
      .channels = 2,
      .source = VarSource::kColor,
  };
  layout.count = 1;
  layout.floats = 4;
  return layout;
}

// A 2-channel color var whose render buffer is `buffer`.
FilmVar ColorOf(std::span<float> buffer) {
  return {.source = VarSource::kColor, .pixels = buffer, .channels = 2};
}

// Writes `means`, the mean of `passes` passes, into `film`.
void WriteFilm(HostFilm& film, const std::vector<float>& means,
               std::uint64_t passes) {
  const auto written =
      film.Write(means.size(), passes, [&](std::span<float> into) {
        std::ranges::copy(means, into.begin());
        return std::expected<void, core::Error>();
      });
  EXPECT_TRUE(written.has_value());
}

// A film of 1 pass whose values are 4 and one of 3 passes whose values are
// 0 hold 4 samples whose mean is 1: the merge weighs each film by its
// passes.
TEST(MergeFilmsTest, WeighsEachFilmByItsPasses) {
  std::array<HostFilm, 2> films;
  WriteFilm(films.at(0), {4.0F, 4.0F, 8.0F, -4.0F}, 1);
  WriteFilm(films.at(1), {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  std::vector<float> buffer(4, -1.0F);
  const std::array vars = {ColorOf(buffer)};

  EXPECT_EQ(MergeFilms(films, TwoPixels(), vars), 4U);

  EXPECT_EQ(buffer, (std::vector<float>{1.0F, 1.0F, 2.0F, -1.0F}));
}

// A device that took no pass holds nothing worth merging, whatever its film
// holds: the merge is the other film, bit for bit.
TEST(MergeFilmsTest, LeavesOutAFilmOfNoPass) {
  std::array<HostFilm, 3> films;
  WriteFilm(films.at(0), {9.0F, 9.0F, 9.0F, 9.0F}, 0);
  WriteFilm(films.at(1), {0.1F, 0.2F, 0.3F, 0.4F}, 5);
  std::vector<float> buffer(4, -1.0F);
  const std::array vars = {ColorOf(buffer)};

  EXPECT_EQ(MergeFilms(films, TwoPixels(), vars), 5U);

  EXPECT_EQ(buffer, (std::vector<float>{0.1F, 0.2F, 0.3F, 0.4F}));
}

// No pass at all leaves the render buffers as they were.
TEST(MergeFilmsTest, LeavesTheBuffersWithoutAnyPass) {
  std::array<HostFilm, 2> films;
  std::vector<float> buffer(4, -1.0F);
  const std::array vars = {ColorOf(buffer)};

  EXPECT_EQ(MergeFilms(films, TwoPixels(), vars), 0U);

  EXPECT_EQ(buffer, std::vector<float>(4, -1.0F));
}

// The films are merged in their order: the same films in the same order
// give the same bits, the first film's values the running mean's start.
TEST(MergeFilmsTest, MergesTheFilmsInTheirOrder) {
  const std::vector<float> first = {0.1F, 0.7F, 1.3F, 2.9F};
  const std::vector<float> second = {0.3F, 0.11F, 5.0F, 0.01F};
  const std::vector<float> third = {7.0F, 0.33F, 0.2F, 1.7F};
  const auto merged =
      [&](const std::array<const std::vector<float>*, 3>& order) {
        std::array<HostFilm, 3> films;
        WriteFilm(films.at(0), *order.at(0), 3);
        WriteFilm(films.at(1), *order.at(1), 5);
        WriteFilm(films.at(2), *order.at(2), 7);
        std::vector<float> buffer(4, 0.0F);
        const std::array vars = {ColorOf(buffer)};
        static_cast<void>(MergeFilms(films, TwoPixels(), vars));
        return buffer;
      };

  const std::vector<float> once = merged({&first, &second, &third});
  EXPECT_EQ(merged({&first, &second, &third}), once);
  // The count-weighted mean: (3·first + 5·second + 7·third) / 15.
  for (std::size_t index = 0; index < once.size(); ++index) {
    const float expected =
        ((3.0F * first.at(index)) + (5.0F * second.at(index)) +
         (7.0F * third.at(index))) /
        15.0F;
    EXPECT_NEAR(once.at(index), expected, 1e-5F);
  }
}

// A copy that fails leaves the film with no pass, so the merge skips it.
TEST(HostFilmTest, HoldsNoPassAfterAFailedCopy) {
  HostFilm film;
  WriteFilm(film, {1.0F, 2.0F}, 4);

  const auto written = film.Write(2, 8, [](std::span<float>) {
    return std::expected<void, core::Error>(std::unexpected(
        core::Error(core::ErrorCode::kUnavailable, "copy failed")));
  });

  EXPECT_FALSE(written.has_value());
  std::uint64_t passes = 1;
  film.Read([&](const FilmView& view) { passes = view.passes; });
  EXPECT_EQ(passes, 0U);
}

}  // namespace
}  // namespace umbra::device
