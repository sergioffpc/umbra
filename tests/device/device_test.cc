// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of device names, of the pass counter devices share and of the merge
// of their films (see include/umbra/device/device.h). The counter balances
// devices only if every pass is taken exactly once, in batches, whatever the
// batch size, and a product renders exactly its samples per pixel only if
// the last batch is cut there; the render stops at the first failure. On a
// coordinator, blocks taken for workers may come back as returned ranges:
// the counter hands them out again before new passes, and its own devices
// wait at the end of a product until no block can come back, so a pass
// handed back is neither lost nor rendered twice. The merge is right when each
// value is the mean of the films' means weighted by their passes, which is the
// mean of every sample, when a device that rendered nothing is left out, and
// when the films are taken in a fixed order, so the same counts give the same
// bits.

#include "umbra/device/device.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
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

// A block taken for a worker and partly returned: the next block is the
// returned range, before any new pass, cut at the size asked for.
TEST(PassCounterTest, HandsOutAReturnedRangeBeforeNewPasses) {
  PassCounter passes(10);
  const PassBatch block = passes.TakeBlock(4);
  ASSERT_EQ(block.first, 0U);
  ASSERT_EQ(block.end, 4U);
  passes.Count(1);
  passes.Return({.first = 1, .end = 4});

  const PassBatch first = passes.TakeBlock(2);
  const PassBatch second = passes.TakeBlock(5);
  const PassBatch third = passes.TakeBlock(5);

  EXPECT_EQ(std::pair(first.first, first.end), std::pair(1U, 3U));
  EXPECT_EQ(std::pair(second.first, second.end), std::pair(3U, 4U));
  EXPECT_EQ(std::pair(third.first, third.end), std::pair(4U, 9U));
}

// The counter is spent only when every pass is taken, none is returned and
// no block is held: a block held may still come back.
TEST(PassCounterTest, IsSpentOnlyOnceNoBlockCanComeBack) {
  PassCounter passes(4);
  static_cast<void>(passes.TakeBlock(4));
  EXPECT_FALSE(passes.IsSpent());

  passes.Count(2);
  passes.Return({.first = 2, .end = 4});
  EXPECT_FALSE(passes.IsSpent());

  static_cast<void>(passes.TakeBlock(4));
  passes.Count(2);
  EXPECT_TRUE(passes.IsSpent());
}

// A device of the coordinator that finds every pass taken waits while a
// worker holds a block, and renders what the worker returns of it.
TEST(PassCounterTest, ADeviceRendersWhatAWorkerReturnsAfterTheLastPass) {
  PassCounter passes(8);
  static_cast<void>(passes.TakeBlock(8));
  Batches local;

  {
    const std::jthread device([&] { local = TakeAll(passes, 2); });
    passes.Count(3);
    passes.Return({.first = 3, .end = 8});
  }

  EXPECT_EQ(local, (Batches{{3, 5}, {5, 7}, {7, 8}}));
  EXPECT_TRUE(passes.IsSpent());
}

// Workers that take blocks, one of which leaves after rendering part of
// its blocks and returns the rest, while two devices of the coordinator take
// batches: every pass is rendered exactly once, by somebody.
TEST(PassCounterTest, LosesNoReturnedPassAndRendersNoneTwice) {
  constexpr std::uint32_t kSamples = 997;
  PassCounter passes(kSamples);
  std::vector<int> rendered(kSamples);
  std::mutex mutex;
  const auto render = [&](PassBatch batch) {
    const std::scoped_lock lock(mutex);
    for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
      ++rendered.at(pass);
    }
  };
  // Whether a worker of the test stays to the end or leaves.
  enum class Stay : std::uint8_t {
    // It renders whole blocks until the counter is spent.
    kToTheEnd,
    // It renders 3 passes of its fourth block, then returns the rest of it
    // with the block it holds next.
    kUntilItLeaves,
  };
  const auto worker = [&](Stay stay) {
    for (int blocks = 0; !passes.IsSpent(); ++blocks) {
      const PassBatch block = passes.TakeBlock(11);
      if (block.IsEmpty()) {
        std::this_thread::yield();
        continue;
      }
      if (stay == Stay::kUntilItLeaves && blocks == 3) {
        const PassBatch next = passes.TakeBlock(11);
        const std::uint32_t done = std::min(block.size(), 3U);
        render({.first = block.first, .end = block.first + done});
        passes.Count(done);
        passes.Return({.first = block.first + done, .end = block.end});
        passes.Return(next);
        return;
      }
      render(block);
      passes.Count(block.size());
    }
  };
  const auto device = [&](std::uint32_t size) {
    BatchLog unrecorded;
    const std::expected<void, std::string> done =
        passes.ForEachBatch(size, unrecorded, [&](PassBatch batch) {
          render(batch);
          return std::expected<void, std::string>();
        });
    EXPECT_TRUE(done.has_value());
  };

  {
    const std::jthread leaving([&] { worker(Stay::kUntilItLeaves); });
    const std::jthread staying([&] { worker(Stay::kToTheEnd); });
    const std::jthread first([&] { device(2); });
    const std::jthread second([&] { device(5); });
  }

  EXPECT_EQ(rendered, std::vector<int>(kSamples, 1));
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
