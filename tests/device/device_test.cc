// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of device names, of what each device answers the render that drives it,
// of the pass counter devices share and of the merge of their films (see
// include/umbra/device/device.h, include/umbra/device/pass_counter.h and
// include/umbra/device/host_film.h). A device's answers are right when the
// render counts only work it did and waits only for copies it makes: a device
// renders unless it only checks the commits, its figures are its own unless it
// stands for remote render nodes, and it answers a copy request when it hands
// its film off between batches. The counter balances devices only if every pass
// is taken exactly once, in batches, whatever the batch size, and a product
// renders exactly its samples per pixel only if the last batch is cut there;
// the render stops at the first failure. The merge is right when each value is
// the mean of the films' means weighted by their counts of its pixel, which is
// the mean of every sample of the pixel, and each count the sum of theirs, when
// a device that rendered nothing is left out, and when the films are taken in a
// fixed order, so the same counts give the same bits. Taken while the devices
// render, from the copies of their films, the ranges of passes a take gives are
// right when they are exactly the passes its means average. A product a resumed
// run takes up from its checkpoint
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) is right when every
// pass reaches the merge exactly once, those its checkpoint's film holds and
// those its devices render after, so that the merged image is the mean of every
// sample, as a run that never stopped gives it, up to the rounding of the
// merge. A device's hand-off of its film is right when its memory follows the
// ranges of passes its film gains, never the samples per pixel asked for, which
// may be more than a machine holds, and when it answers each copy request once.
// On a render node, the devices swap and zero: the partial films taken while
// they render are right when each holds the mean of exactly the passes of its
// ranges, and folding them all, in the order they come, gives the
// count-weighted mean of every pass, each pass in one film only.

#include "umbra/device/device.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/image.h"
#include "umbra/device/product_passes.h"

namespace umbra::device {
namespace {

// The batches a loop took, each as its first pass and the pass after its
// last.
using Batches = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// The batches of `size` a loop over `passes` takes.
Batches TakeAll(PassCounter& passes, std::uint32_t size) {
  Batches batches;
  BatchLog unrecorded;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      BatchSize::Fixed(size), unrecorded, [&](PassBatch batch) {
        batches.emplace_back(batch.first, batch.end);
        return std::expected<void, std::string>();
      });
  EXPECT_TRUE(rendered.has_value());
  return batches;
}

// A log of room for 2 batches handed 3 keeps the first 2, and counts all 3.
TEST(BatchLogTest, KeepsTheFirstBatchesOnceFull) {
  BatchLog log(2);
  log.Allocate();
  for (std::uint32_t first = 0; first < 3; ++first) {
    log.Record({.first = first, .passes = 1, .time = std::chrono::seconds(1)});
  }
  ASSERT_EQ(log.records().size(), 2U);
  EXPECT_EQ(log.records()[1].first, 1U);
  EXPECT_EQ(log.batches(), 3U);
  EXPECT_EQ(log.passes(), 3U);
  EXPECT_EQ(log.time(), std::chrono::seconds(3));
}

// A feed that hands out `passes` passes one batch at a time, and before
// every batch but the first waits `wait` for it, calling the device's idle
// first, as a render node's feed waits for a block.
class WaitingFeed final : public PassFeed {
 public:
  WaitingFeed(std::uint32_t passes, std::chrono::milliseconds wait)
      : passes_(passes), wait_(wait) {}

  PassBatch Take(std::uint32_t size) override {
    const std::uint32_t first = next_;
    next_ = std::min(passes_, next_ + size);
    return {.first = first, .end = next_};
  }

  PassBatch TakeOrIdle(std::uint32_t size, FeedIdle& idle) override {
    if (next_ > 0 && next_ < passes_) {
      idle.BeforeWait();
      std::this_thread::sleep_for(wait_);
    }
    return Take(size);
  }

 private:
  std::uint32_t passes_;
  std::chrono::milliseconds wait_;
  std::uint32_t next_ = 0;
};

// A log that keeps no batch still counts them, the passes its device
// rendered and the time it waited for its feed: a render node reports them
// for every device, traced or not.
TEST(BatchLogTest, CountsThePassesAndTheWaitsForTheFeedWithoutRecording) {
  constexpr std::chrono::milliseconds kWait{20};
  WaitingFeed feed(6, kWait);
  PassCounter passes(6, feed);
  BatchLog unrecorded;
  int idles = 0;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      BatchSize::Fixed(2), unrecorded,
      [](PassBatch /*batch*/) { return std::expected<void, std::string>(); },
      [&idles] {
        ++idles;
        return std::expected<void, std::string>();
      });
  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(idles, 2);
  EXPECT_EQ(unrecorded.passes(), 6U);
  EXPECT_EQ(unrecorded.batches(), 3U);
  EXPECT_GE(unrecorded.waited(), 2 * kWait);
  EXPECT_TRUE(unrecorded.records().empty());
}

// A counter of its own makes no device wait.
TEST(BatchLogTest, CountsNoWaitWithoutAFeed) {
  PassCounter passes(5);
  BatchLog unrecorded;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      BatchSize::Fixed(2), unrecorded,
      [](PassBatch /*batch*/) { return std::expected<void, std::string>(); });
  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(unrecorded.passes(), 5U);
  EXPECT_EQ(unrecorded.waited(), std::chrono::steady_clock::duration{});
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

  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      BatchSize::Fixed(1), unrecorded, [&](PassBatch batch) {
        batches.emplace_back(batch.first, batch.end);
        return batch.first == 1 ? std::expected<void, std::string>(
                                      std::unexpected("pass 1 failed"))
                                : std::expected<void, std::string>();
      });

  ASSERT_FALSE(rendered.has_value());
  EXPECT_EQ(rendered.error(), "pass 1 failed");
  EXPECT_EQ(batches, (Batches{{0, 1}, {1, 2}}));
}

// The pixels of TwoPixels, and the floats of its one var's plane.
constexpr std::size_t kPixels = 2;
constexpr std::size_t kMeans = 4;

// The layout of a film over a window of 2 × 1 pixels: its count plane, 2
// floats, then one 2-channel plane, 4 floats.
FilmLayout TwoPixels() {
  FilmLayout layout;
  layout.storage.at(0) = {
      .offset = kPixels,
      .channels = 2,
      .source = VarSource::kColor,
  };
  layout.count = 1;
  layout.pixels = kPixels;
  layout.floats = kPixels + kMeans;
  return layout;
}

// A 2-channel color var whose render buffer is `buffer`.
FilmVar ColorOf(std::span<float> buffer) {
  return {.source = VarSource::kColor, .pixels = buffer, .channels = 2};
}

// The render buffers of a film of TwoPixels: each pixel's count, and the
// color's means, all `value`. They never move, since `vars` views `color`.
struct Buffers {
  explicit Buffers(float value)
      : counts(kPixels, value), color(kMeans, value), vars{ColorOf(color)} {}
  Buffers(const Buffers&) = delete;
  Buffers& operator=(const Buffers&) = delete;
  Buffers(Buffers&&) = delete;
  Buffers& operator=(Buffers&&) = delete;
  ~Buffers() = default;

  // The buffers as a merge writes them.
  [[nodiscard]] FilmBuffers View() { return {.counts = counts, .vars = vars}; }

  std::vector<float> counts;
  std::vector<float> color;
  std::array<FilmVar, 1> vars;
};

// A film of TwoPixels: the pixels' counts, `counts`, then `means`.
std::vector<float> FilmOf(const std::array<float, kPixels>& counts,
                          const std::vector<float>& means) {
  std::vector<float> film(counts.begin(), counts.end());
  film.insert(film.end(), means.begin(), means.end());
  return film;
}

// Writes into `film` a film of TwoPixels of `passes` passes: `counts`, the
// samples of each pixel, then `means`.
void WriteFilm(HostFilm& film, const std::array<float, kPixels>& counts,
               const std::vector<float>& means, std::uint32_t passes) {
  const std::vector<float> floats = FilmOf(counts, means);
  const auto written =
      film.Write(TwoPixels(), PassRanges{{.first = 0, .end = passes}},
                 [&](std::span<float> into) {
                   std::ranges::copy(floats, into.begin());
                   return std::expected<void, core::Error>();
                 });
  EXPECT_TRUE(written.has_value());
}

// Writes `means`, the mean of `passes` passes in each pixel, into `film`.
void WriteFilm(HostFilm& film, const std::vector<float>& means,
               std::uint32_t passes) {
  const auto count = static_cast<float>(passes);
  WriteFilm(film, {count, count}, means, passes);
}

// A film of 1 pass whose values are 4 and one of 3 passes whose values are
// 0 hold 4 samples whose mean is 1: the merge weighs each film by its
// passes.
TEST(TakeFilmsTest, WeighsEachFilmByItsPasses) {
  std::array<HostFilm, 2> films;
  WriteFilm(films.at(0), {4.0F, 4.0F, 8.0F, -4.0F}, 1);
  WriteFilm(films.at(1), {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeFilms(films, TwoPixels(), buffers.View()), 4U);

  EXPECT_EQ(buffers.color, (std::vector<float>{1.0F, 1.0F, 2.0F, -1.0F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{4.0F, 4.0F}));
}

// Films whose pixels hold different counts merge each pixel weighted by its
// own: the first pixel 1 sample of 4 and 3 of 0, a mean of 1; the second 3
// samples of 4 and 1 of 0, a mean of 3. Every pixel's count is the sum.
TEST(TakeFilmsTest, WeighsEachPixelByItsCount) {
  std::array<HostFilm, 2> films;
  WriteFilm(films.at(0), {1.0F, 3.0F}, {4.0F, 8.0F, 4.0F, 8.0F}, 3);
  WriteFilm(films.at(1), {3.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeFilms(films, TwoPixels(), buffers.View()), 6U);

  EXPECT_EQ(buffers.color, (std::vector<float>{1.0F, 2.0F, 3.0F, 6.0F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{4.0F, 4.0F}));
}

// A device that took no pass holds nothing worth merging, whatever its film
// holds: the merge is the other film, bit for bit.
TEST(TakeFilmsTest, LeavesOutAFilmOfNoPass) {
  std::array<HostFilm, 3> films;
  WriteFilm(films.at(0), {9.0F, 9.0F, 9.0F, 9.0F}, 0);
  WriteFilm(films.at(1), {0.1F, 0.2F, 0.3F, 0.4F}, 5);
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeFilms(films, TwoPixels(), buffers.View()), 5U);

  EXPECT_EQ(buffers.color, (std::vector<float>{0.1F, 0.2F, 0.3F, 0.4F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{5.0F, 5.0F}));
}

// No pass at all leaves the render buffers as they were.
TEST(TakeFilmsTest, LeavesTheBuffersWithoutAnyPass) {
  std::array<HostFilm, 2> films;
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeFilms(films, TwoPixels(), buffers.View()), 0U);

  EXPECT_EQ(buffers.color, std::vector<float>(kMeans, -1.0F));
  EXPECT_EQ(buffers.counts, std::vector<float>(kPixels, -1.0F));
}

// A take empties the films: a second take finds no pass, and leaves the
// render buffers as the first left them.
TEST(TakeFilmsTest, TakesEachFilmOnce) {
  std::array<HostFilm, 2> films;
  WriteFilm(films.at(0), {4.0F, 4.0F, 8.0F, -4.0F}, 1);
  WriteFilm(films.at(1), {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  Buffers buffers(-1.0F);
  ASSERT_EQ(TakeFilms(films, TwoPixels(), buffers.View()), 4U);

  EXPECT_EQ(TakeFilms(films, TwoPixels(), buffers.View()), 0U);

  EXPECT_EQ(buffers.color, (std::vector<float>{1.0F, 1.0F, 2.0F, -1.0F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{4.0F, 4.0F}));
}

// The films are merged in their order: the same films in the same order
// give the same bits, the first film's values the running mean's start.
TEST(TakeFilmsTest, MergesTheFilmsInTheirOrder) {
  const std::vector<float> first = {0.1F, 0.7F, 1.3F, 2.9F};
  const std::vector<float> second = {0.3F, 0.11F, 5.0F, 0.01F};
  const std::vector<float> third = {7.0F, 0.33F, 0.2F, 1.7F};
  const auto merged =
      [&](const std::array<const std::vector<float>*, 3>& order) {
        std::array<HostFilm, 3> films;
        WriteFilm(films.at(0), *order.at(0), 3);
        WriteFilm(films.at(1), *order.at(1), 5);
        WriteFilm(films.at(2), *order.at(2), 7);
        Buffers buffers(0.0F);
        static_cast<void>(TakeFilms(films, TwoPixels(), buffers.View()));
        return buffers.color;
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
  WriteFilm(film, {1.0F, 2.0F, 3.0F, 4.0F}, 4);

  const auto written = film.Write(
      TwoPixels(), PassRanges{{.first = 0, .end = 8}}, [](std::span<float>) {
        return std::expected<void, core::Error>(std::unexpected(
            core::Error(core::ErrorCode::kUnavailable, "copy failed")));
      });

  EXPECT_FALSE(written.has_value());
  std::uint32_t passes = 1;
  film.Read([&](const FilmView& view) { passes = view.passes; });
  EXPECT_EQ(passes, 0U);
}

// Every request is numbered, from 1.
TEST(CopyRequestTest, NumbersEveryRequest) {
  CopyRequest copies;
  EXPECT_EQ(copies.generation(), 0U);
  copies.Raise();
  EXPECT_EQ(copies.generation(), 1U);
  copies.Raise();
  EXPECT_EQ(copies.generation(), 2U);
}

// Touching ranges merge into one, whatever the order they come in, and
// their passes are counted once each.
TEST(PassRangesTest, MergesTouchingRangesInAnyOrder) {
  PassRanges ranges;
  ranges.Add({.first = 8, .end = 12});
  ranges.Add({.first = 0, .end = 4});
  ranges.Add({.first = 4, .end = 6});
  ranges.Add({.first = 20, .end = 22});

  EXPECT_EQ(ranges.passes(), 12U);
  EXPECT_EQ(ranges, (PassRanges{{.first = 0, .end = 6},
                                {.first = 8, .end = 12},
                                {.first = 20, .end = 22}}));
  ranges.Add({.first = 6, .end = 8});
  EXPECT_EQ(ranges,
            (PassRanges{{.first = 0, .end = 12}, {.first = 20, .end = 22}}));
}

// A product may ask for any samples per pixel the protocol carries, far
// more than a machine could hold a range for each: the hand-off's memory
// follows the ranges its film gains, batch after batch, not the passes
// asked for (docs/adr/0003-no-allocations-on-the-hot-path.md): one that made
// room for every pass asked for would run out of memory here, and the
// host's film gets the ranges the device rendered.
TEST(FilmHandOffTest, HoldsRoomForTheRangesItGainsNotThePassesAskedFor) {
  FrameParameters frame;
  frame.samples_per_pixel = 0xFFFFFFFFU;
  HostFilm host;
  const FilmLayout layout = TwoPixels();
  FilmHandOff hand_off(frame, layout, host);
  const auto copy = [](std::span<float> into) {
    std::ranges::fill(into, 0.5F);
    return std::expected<void, core::Error>();
  };

  // The batches of one device of three, which take turns.
  for (const PassBatch batch :
       {PassBatch{.first = 0, .end = 4}, PassBatch{.first = 12, .end = 16},
        PassBatch{.first = 24, .end = 28}}) {
    ASSERT_TRUE(hand_off.AfterBatch(batch, copy).has_value());
  }

  ASSERT_TRUE(hand_off.AtTheEnd(copy).has_value());

  PassRanges ranges;
  host.Read([&](const FilmView& view) {
    if (view.ranges != nullptr) {
      ranges = *view.ranges;
    }
  });
  EXPECT_EQ(ranges, (PassRanges{{.first = 0, .end = 4},
                                {.first = 12, .end = 16},
                                {.first = 24, .end = 28}}));
}

// A stopped counter hands out no more passes: a device's loop ends after
// the batch it renders, and no pass is handed out after, whatever is left.
TEST(PassCounterTest, HandsOutNothingOnceStopped) {
  PassCounter passes(64);
  BatchLog unrecorded;
  std::uint32_t taken = 0;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      BatchSize::Fixed(4), unrecorded, [&](PassBatch batch) {
        taken += batch.size();
        if (taken == 8) {
          passes.Stop();
        }
        return std::expected<void, std::string>();
      });

  EXPECT_TRUE(rendered.has_value());
  EXPECT_EQ(taken, 8U);
  EXPECT_TRUE(passes.IsStopped());
  EXPECT_TRUE(passes.Take(1).IsEmpty());
}

// The sample of `pass` at `value`, one of a film's means: distinct for
// every pass, so a mean tells which passes it averages.
float SampleOf(std::uint32_t pass, std::size_t value) {
  return static_cast<float>((pass * 7U) % 13U) + static_cast<float>(value);
}

// Renders `batch` into `film`, a film of TwoPixels that holds `held` passes,
// as a device does: each mean the running mean of SampleOf over its passes,
// and each pixel's count the passes it then holds.
void RenderBatch(std::vector<float>& film, std::uint32_t held,
                 PassBatch batch) {
  const std::span<float> means = std::span(film).subspan(kPixels);
  for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
    const PassCounts counts{.before = held + (pass - batch.first), .batch = 1};
    for (std::size_t value = 0; value < means.size(); ++value) {
      means[value] = UpdateMean(means[value], SampleOf(pass, value), counts);
    }
  }
  std::ranges::fill(std::span(film).first(kPixels),
                    static_cast<float>(held + batch.size()));
}

// Films taken while two devices render: the host raises copy requests as
// the devices take batches, and takes whatever copies their films hold.
// The ranges each take gives are exactly the passes its means average,
// every copy of every film: as many passes, and the mean of SampleOf over
// them; and the takes together hold every pass.
TEST(TakeFilmsTest, GivesTheRangesOfTheMeansItTakesWhileDevicesRender) {
  constexpr std::uint32_t kPasses = 4096;
  PassCounter passes(kPasses);
  CopyRequest copies;
  FrameParameters frame;
  frame.copies = &copies;
  std::array<HostFilm, 2> films;
  const FilmLayout layout = TwoPixels();
  const auto device = [&](HostFilm& host, std::uint32_t size) {
    FilmHandOff hand_off(frame, layout, host);
    std::vector<float> film(layout.floats, 0.0F);
    BatchLog unrecorded;
    const auto copy = [&](std::span<float> into) {
      std::ranges::copy(film, into.begin());
      return std::expected<void, core::Error>();
    };
    const std::expected<void, core::Error> rendered = passes.ForEachBatch(
        BatchSize::Fixed(size), unrecorded,
        [&](PassBatch batch) -> std::expected<void, core::Error> {
          RenderBatch(film, hand_off.passes(), batch);
          return hand_off.AfterBatch(batch, copy);
        });
    EXPECT_TRUE(rendered.has_value());
    EXPECT_TRUE(hand_off.AtTheEnd(copy).has_value());
  };
  // Every pass a take gave.
  PassRanges all;
  // Checks the take of what the films hold now.
  const auto check = [&] {
    Buffers buffers(0.0F);
    const std::vector<float>& buffer = buffers.color;
    PassRanges ranges;
    const std::uint32_t merged =
        TakeFilms(films, layout, buffers.View(), &ranges);
    ASSERT_EQ(ranges.passes(), merged);
    all.Add(ranges);
    if (merged == 0) {
      return;
    }
    EXPECT_EQ(buffers.counts,
              std::vector<float>(kPixels, static_cast<float>(merged)));
    for (std::size_t value = 0; value < kMeans; ++value) {
      double sum = 0.0;
      for (const PassBatch& range : ranges.ranges()) {
        for (std::uint32_t pass = range.first; pass < range.end; ++pass) {
          sum += static_cast<double>(SampleOf(pass, value));
        }
      }
      EXPECT_NEAR(buffer.at(value), sum / static_cast<double>(merged), 1e-3);
    }
  };

  {
    const std::jthread first([&] { device(films.at(0), 3); });
    const std::jthread second([&] { device(films.at(1), 5); });
    while (passes.taken() < passes.count()) {
      static_cast<void>(copies.Raise());
      check();
      std::this_thread::yield();
    }
  }

  check();
  EXPECT_EQ(all, (PassRanges{{.first = 0, .end = kPasses}}));
}

// What tells the devices of a test when a partial film is due: every
// `every`th batch of any device, as `asks` says, and a device that has
// handed its film over has the partial film taken at once, through
// `taken`.
class EveryFewBatches final : public FilmSchedule {
 public:
  EveryFewBatches(std::uint32_t every, std::function<void()> ask,
                  std::function<void()> take)
      : every_(every), ask_(std::move(ask)), take_(std::move(take)) {}

  void AfterBatch() override {
    if (batches_.fetch_add(1) % every_ == every_ - 1) {
      ask_();
    }
  }

  void AfterHandOver() override { take_(); }

 private:
  std::uint32_t every_;
  std::function<void()> ask_;
  std::function<void()> take_;
  // The batches rendered so far, by every device.
  std::atomic<std::uint32_t> batches_{0};
};

// The mean of SampleOf at `value` over the passes of `ranges`.
double MeanOf(const PassRanges& ranges, std::size_t value) {
  double sum = 0.0;
  for (const PassBatch& range : ranges.ranges()) {
    for (std::uint32_t pass = range.first; pass < range.end; ++pass) {
      sum += static_cast<double>(SampleOf(pass, value));
    }
  }
  return sum / static_cast<double>(ranges.passes());
}

// Two devices of a render node render a product, swap and zero, a partial
// film asked for every few batches, as a render node does every T, and
// taken once a device has handed its film over: each partial film holds
// the mean of SampleOf over exactly its passes, and the coordinator's fold
// of them all, in the order they come, holds every pass once, and the mean
// of SampleOf over every pass, up to the rounding of the merges.
TEST(PartialFilmsTest, FoldToTheMeanOfEveryPassWeightedByTheirCounts) {
  constexpr std::uint32_t kPasses = 4096;
  PassCounter passes(kPasses);
  CopyRequest requests;
  FrameParameters frame;
  frame.copies = &requests;
  std::array<HostFilm, 2> films;
  const FilmLayout layout = TwoPixels();
  std::vector<float> buffer(kMeans, 0.0F);
  const std::array vars = {ColorOf(buffer)};
  PartialFilms partial(films, layout, vars, requests);
  const auto device = [&](HostFilm& host, std::uint32_t size) {
    FilmHandOff hand_off(frame, layout, host);
    std::vector<float> film(layout.floats, -1.0F);
    BatchLog unrecorded;
    const auto copy = [&](std::span<float> into) {
      std::ranges::copy(film, into.begin());
      return std::expected<void, core::Error>();
    };
    const std::expected<void, core::Error> rendered = passes.ForEachBatch(
        BatchSize::Fixed(size), unrecorded,
        [&](PassBatch batch) -> std::expected<void, core::Error> {
          RenderBatch(film, hand_off.passes(), batch);
          return hand_off.AfterBatch(batch, copy);
        });
    EXPECT_TRUE(rendered.has_value());
    EXPECT_TRUE(hand_off.AtTheEnd(copy).has_value());
  };
  // The coordinator's film, and the passes it holds, which the devices'
  // threads fold into, one at a time.
  std::mutex folding;
  Buffers folded(0.0F);
  PassRanges folded_ranges;
  std::uint32_t folded_passes = 0;
  std::uint64_t partial_films = 0;
  const FilmSink send = [&](const FilmBuffers& film, const PassRanges& ranges) {
    const std::scoped_lock lock(folding);
    ++partial_films;
    ASSERT_EQ(film.vars.size(), 1U);
    for (const float count : film.counts) {
      EXPECT_EQ(count, static_cast<float>(ranges.passes()));
    }
    for (std::size_t value = 0; value < kMeans; ++value) {
      EXPECT_NEAR(film.vars.front().pixels[value], MeanOf(ranges, value), 1e-3);
    }
    PassRanges all = folded_ranges;
    all.Add(ranges);
    EXPECT_EQ(all.passes(), folded_ranges.passes() + ranges.passes())
        << "a pass in two partial films";
    folded_ranges = all;
    // The film as it goes on the wire: its counts, then its one plane.
    std::vector<float> floats(film.counts.begin(), film.counts.end());
    floats.insert(floats.end(), film.vars.front().pixels.begin(),
                  film.vars.front().pixels.end());
    folded_passes += MergeFilm({.means = floats, .passes = ranges.passes()},
                               folded_passes, layout, folded.View());
  };

  EveryFewBatches schedule(
      7, [&] { partial.Ask(); },
      [&] { static_cast<void>(partial.Take(send)); });
  frame.partial_films = &schedule;
  {
    const std::jthread first([&] { device(films.at(0), 3); });
    const std::jthread second([&] { device(films.at(1), 5); });
  }
  // What the devices handed over after the last take: the last film.
  static_cast<void>(partial.Take(send));

  EXPECT_GT(partial_films, 1U);
  EXPECT_EQ(folded_passes, kPasses);
  EXPECT_EQ(folded_ranges, (PassRanges{{.first = 0, .end = kPasses}}));
  EXPECT_EQ(folded.counts,
            std::vector<float>(kPixels, static_cast<float>(kPasses)));
  for (std::size_t value = 0; value < kMeans; ++value) {
    EXPECT_NEAR(folded.color.at(value), MeanOf(folded_ranges, value), 1e-3);
  }
}

// A device that hands its film over twice before the host takes it: the
// host holds one film of both hand-overs, each pixel weighted by its counts,
// and the take leaves it with none.
TEST(HostFilmTest, AddsAHandOverToWhatItHolds) {
  HostFilm film;
  // A film of `passes` passes in each pixel, every mean `value`.
  const auto filled = [](float passes, float value) {
    return [passes, value](std::span<float> into) {
      std::ranges::fill(into.first(kPixels), passes);
      std::ranges::fill(into.subspan(kPixels), value);
      return std::expected<void, core::Error>();
    };
  };
  ASSERT_TRUE(film.Add(TwoPixels(), PassRanges{{.first = 0, .end = 1}},
                       filled(1.0F, 4.0F))
                  .has_value());
  ASSERT_TRUE(film.Add(TwoPixels(), PassRanges{{.first = 1, .end = 4}},
                       filled(3.0F, 0.0F))
                  .has_value());
  std::vector<float> means;
  PassRanges ranges;
  film.Take([&](const FilmView& view) {
    means.assign(view.means.begin(), view.means.end());
    ranges = *view.ranges;
  });
  std::uint64_t left = 1;
  film.Read([&](const FilmView& view) { left = view.passes; });

  EXPECT_EQ(means, FilmOf({4.0F, 4.0F}, std::vector<float>(kMeans, 1.0F)));
  EXPECT_EQ(ranges, (PassRanges{{.first = 0, .end = 4}}));
  EXPECT_EQ(left, 0U);
}

// A device copies its film after the batch that follows a request, once
// per request: a batch with no new request copies nothing.
TEST(FilmHandOffTest, CopiesOncePerRequestItAnswers) {
  CopyRequest copies;
  FrameParameters frame;
  frame.copies = &copies;
  HostFilm host;
  const FilmLayout layout = TwoPixels();
  FilmHandOff hand_off(frame, layout, host);
  int copied = 0;
  const auto copy = [&copied](std::span<float> into) {
    ++copied;
    std::ranges::fill(into, 1.0F);
    return std::expected<void, core::Error>();
  };

  ASSERT_TRUE(hand_off.AfterBatch({.first = 0, .end = 2}, copy).has_value());
  const int unasked = copied;
  copies.Raise();
  ASSERT_TRUE(hand_off.AfterBatch({.first = 2, .end = 4}, copy).has_value());
  const int answered = copied;
  ASSERT_TRUE(hand_off.AfterBatch({.first = 4, .end = 6}, copy).has_value());

  EXPECT_EQ(unasked, 0);
  EXPECT_EQ(answered, 1);
  EXPECT_EQ(copied, 1);
}

// A product of 10 passes whose checkpoint holds the first 6 takes the 4
// others, from pass 6, as any counter would.
TEST(ResumedPassCounterTest, TakesThePassesAfterAHeldStart) {
  PassCounter passes(10, PassRanges{{.first = 0, .end = 6}}, nullptr);

  EXPECT_EQ(TakeAll(passes, 3), (Batches{{6, 9}, {9, 10}}));
  EXPECT_EQ(passes.taken(), 10U);
}

// The passes missing between held ranges, as a crash's checkpoint leaves
// them, are taken in batches that never span a held pass, and every pass
// reads as taken once they are.
TEST(ResumedPassCounterTest, TakesTheGapsWithoutSpanningAHeldPass) {
  PassCounter passes(
      16, PassRanges{{.first = 0, .end = 4}, {.first = 8, .end = 12}}, nullptr);

  EXPECT_EQ(TakeAll(passes, 3), (Batches{{4, 7}, {7, 8}, {12, 15}, {15, 16}}));
  EXPECT_EQ(passes.taken(), 16U);
}

// A product its checkpoint holds whole renders no pass.
TEST(ResumedPassCounterTest, TakesNothingWhenEveryPassIsHeld) {
  PassCounter passes(8, PassRanges{{.first = 0, .end = 8}}, nullptr);

  EXPECT_EQ(TakeAll(passes, 4), Batches{});
  EXPECT_EQ(passes.taken(), 8U);
}

// The passes of the resume tests' product: many batches of each device.
constexpr std::uint32_t kResumedPasses = 2048;

// How often each pass of the resume tests' product reached a film.
using Tally = std::array<std::atomic<int>, kResumedPasses>;

// The mean of SampleOf over every pass of the resume tests' product, at
// `value`: what a run that never stopped merges, computed apart from any
// film.
double EveryPassMean(std::size_t value) {
  double sum = 0.0;
  for (std::uint32_t pass = 0; pass < kResumedPasses; ++pass) {
    sum += static_cast<double>(SampleOf(pass, value));
  }
  return sum / kResumedPasses;
}

// When the devices of a run stop its counter, as a run that suspends does:
// after `batches` batches rendered by all of them together, so that the
// stop does not hang on which device's thread starts first.
struct StopAfter {
  // The batches after which the counter stops; never, by default.
  int batches = std::numeric_limits<int>::max();
  // The batches the devices have rendered so far.
  std::atomic<int> rendered{0};
};

// Renders, as a device, batches of `size` from `passes` into `film`, as the
// running mean of SampleOf with the ranges of its passes, counting each
// pass into `tally`, and stops the counter as `stop` says.
void RenderResumed(PassCounter& passes, HostFilm& film, Tally& tally,
                   std::uint32_t size, StopAfter& stop) {
  const FilmLayout layout = TwoPixels();
  std::vector<double> sums(kMeans, 0.0);
  PassRanges ranges;
  BatchLog unrecorded;
  const std::expected<void, std::string> result = passes.ForEachBatch(
      BatchSize::Fixed(size), unrecorded, [&](PassBatch batch) {
        for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
          tally.at(pass).fetch_add(1);
          for (std::size_t value = 0; value < sums.size(); ++value) {
            sums.at(value) += static_cast<double>(SampleOf(pass, value));
          }
        }
        ranges.Add(batch);
        if (stop.rendered.fetch_add(1) + 1 == stop.batches) {
          passes.Stop();
        }
        return std::expected<void, std::string>();
      });
  EXPECT_TRUE(result.has_value());
  EXPECT_TRUE(film.Write(layout, ranges,
                         [&](std::span<float> into) {
                           const auto count =
                               static_cast<double>(ranges.passes());
                           std::ranges::fill(into.first(kPixels),
                                             static_cast<float>(count));
                           std::ranges::transform(
                               sums, into.subspan(kPixels).begin(),
                               [count](double sum) {
                                 return static_cast<float>(sum / count);
                               });
                           return std::expected<void, core::Error>();
                         })
                  .has_value());
}

// A checkpoint's film, as a resumed product holds it: the means
// of `means`, which average the passes of `held`.
void WriteHeld(HostFilm& film, const std::vector<float>& means,
               const PassRanges& held) {
  const auto count = static_cast<float>(held.passes());
  const std::vector<float> floats = FilmOf({count, count}, means);
  EXPECT_TRUE(film.Write(TwoPixels(), held,
                         [&](std::span<float> into) {
                           std::ranges::copy(floats, into.begin());
                           return std::expected<void, core::Error>();
                         })
                  .has_value());
}

// Resumes the product whose checkpoint's film holds `means`, the mean of
// the passes of `held`: two devices render the passes it does not hold,
// each pass counted into `tally`, and the merge takes their films with the
// checkpoint's, as the render pass does. Gives the merged means, and adds
// the passes merged to `merged`.
std::vector<float> Resume(const std::vector<float>& means,
                          const PassRanges& held, Tally& tally,
                          PassRanges& merged) {
  PassCounter passes(kResumedPasses, held, nullptr);
  std::array<HostFilm, 3> films;
  WriteHeld(films.at(2), means, held);
  StopAfter never;
  {
    const std::jthread first(
        [&] { RenderResumed(passes, films.at(0), tally, 3, never); });
    const std::jthread second(
        [&] { RenderResumed(passes, films.at(1), tally, 5, never); });
  }
  Buffers buffers(0.0F);
  static_cast<void>(TakeFilms(films, TwoPixels(), buffers.View(), &merged));
  return buffers.color;
}

// Checks that every pass reached the merge exactly once, between `held`,
// the checkpoint's, and those `tally` counted after it, that `merged` is
// every pass, and that `means` are those of a run that never stopped.
void ExpectEveryPassOnce(const Tally& tally, const PassRanges& held,
                         const PassRanges& merged,
                         const std::vector<float>& means) {
  for (std::uint32_t pass = 0; pass < kResumedPasses; ++pass) {
    const int after = tally.at(pass).load();
    const bool was_held =
        std::ranges::any_of(held.ranges(), [pass](const PassBatch& range) {
          return range.first <= pass && pass < range.end;
        });
    EXPECT_EQ(after, was_held ? 0 : 1) << "pass " << pass;
  }
  EXPECT_EQ(merged, (PassRanges{{.first = 0, .end = kResumedPasses}}));
  for (std::size_t value = 0; value < means.size(); ++value) {
    const double expected = EveryPassMean(value);
    EXPECT_NEAR(means.at(value), expected, expected * 1e-5) << value;
  }
}

// A run suspended in the middle of a product, its counter stopped as two
// devices render, keeps their merged films as its checkpoint; resumed, it
// renders every other pass once, and merges into the image of a run that
// never stopped.
TEST(ResumeTest, ASuspendedProductResumesToTheImageOfOneThatNeverStopped) {
  PassCounter first(kResumedPasses);
  std::array<HostFilm, 2> suspended;
  Tally before{};
  StopAfter suspend{.batches = 40};
  {
    const std::jthread one(
        [&] { RenderResumed(first, suspended.at(0), before, 3, suspend); });
    const std::jthread other(
        [&] { RenderResumed(first, suspended.at(1), before, 5, suspend); });
  }
  Buffers checkpoint(0.0F);
  PassRanges held;
  static_cast<void>(
      TakeFilms(suspended, TwoPixels(), checkpoint.View(), &held));
  ASSERT_GT(held.passes(), 0U);
  ASSERT_LT(held.passes(), kResumedPasses);

  Tally after{};
  PassRanges merged;
  const std::vector<float> means =
      Resume(checkpoint.color, held, after, merged);

  ExpectEveryPassOnce(after, held, merged, means);
}

// A crash's periodic checkpoint misses the batches its devices were
// rendering, so the passes it holds have gaps; resumed, the product renders
// each missing pass once, between and after the held ranges.
TEST(ResumeTest, ACrashedProductResumesToTheImageOfOneThatNeverStopped) {
  const PassRanges held{
      {.first = 0, .end = 300},
      {.first = 305, .end = 900},
      {.first = 911, .end = 1200},
  };
  std::vector<float> checkpoint(kMeans, 0.0F);
  for (std::size_t value = 0; value < checkpoint.size(); ++value) {
    double sum = 0.0;
    for (const PassBatch& range : held.ranges()) {
      for (std::uint32_t pass = range.first; pass < range.end; ++pass) {
        sum += static_cast<double>(SampleOf(pass, value));
      }
    }
    checkpoint.at(value) =
        static_cast<float>(sum / static_cast<double>(held.passes()));
  }

  Tally after{};
  PassRanges merged;
  const std::vector<float> means = Resume(checkpoint, held, after, merged);

  ExpectEveryPassOnce(after, held, merged, means);
}

}  // namespace
}  // namespace umbra::device
