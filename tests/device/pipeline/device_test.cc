// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what the devices of a render share: the counter that they take
// passes from, the log of each device's batches, the hand-off of each device's
// film to the host, and the merge of those films
// (include/umbra/device/pipeline/device.h). The owner files are
// include/umbra/contract/pass/pass_counter.h,
// include/umbra/contract/pass/batch_log.h,
// include/umbra/contract/film/film_hand_off.h and
// include/umbra/contract/film/host_film.h.
//
// An image is right when every sample pass counts in it exactly once. A pass
// that is missing leaves the pixels with fewer samples than asked for. A pass
// that counts twice weighs its samples too much. So most tests number the
// passes, and follow each number from the counter to the merged film. The
// properties:
//
// - Counter. It hands out every pass exactly once, whatever the size of the
//   batches, and cuts the last batch at the product's samples per pixel. The
//   render stops at the first batch that fails.
// - Batch log. It counts every batch, pass and wait of its device, even when it
//   keeps no record of the batches. A render node reports these figures for
//   every device.
// - Merge. Each pixel gets the mean of the films' means, weighted by their
//   counts of that pixel, which is the mean of all its samples. Each count is
//   the sum of the films' counts. A device that rendered nothing is left out.
//   The films merge in a fixed order, so the same films give the same bits.
// - Merge while the devices render. It reads the copies of the device films,
//   and the pass ranges that it gives are exactly the passes that its means
//   average.
// - Hand-off. It answers each copy request once. Its memory follows the pass
//   ranges that the device film gains, never the samples per pixel asked for,
//   which may be more than a machine holds.
// - Failure. A device that fails loses exactly the passes it took that no film
//   of the host holds. Its feed hands those passes out again.
// - Partial films. On a render node, a device hands its film over whole, and
//   starts again at zero passes. Each partial film taken while the devices
//   render holds the mean of exactly the passes of its ranges, and each pass is
//   in one partial film only. Folding them all, in the order they come, gives
//   the mean of every pass.
// - Resumed run. It takes a product up from its checkpoint
//   (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Every pass reaches
//   the merge exactly once: those that the checkpoint's film holds, and those
//   that the devices render after. So the merged image is that of a run that
//   never stopped, up to rounding.
//
// The tests write a range of passes as [first, end), where `end` is the pass
// after the last: [0, 4) is passes 0, 1, 2 and 3.

#include "umbra/device/pipeline/device.h"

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

#include "umbra/base/core/error.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/cpu/cpu_device.h"

namespace umbra::device::pipeline {
namespace {

using base::quantity::PassCount;
using base::quantity::PassIndex;
using base::quantity::SampleCount;

// The batch of the passes from `first` up to, and not including, `end`.
[[maybe_unused]] contract::film::PassBatch Passes(std::uint32_t first,
                                                  std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// The batches a loop took. Each batch is its first pass and the pass after
// its last.
using Batches = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// The batches of `size` a loop over `passes` takes.
Batches TakeAll(contract::pass::PassCounter& passes, std::uint32_t size) {
  Batches batches;
  contract::pass::BatchLog unrecorded;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      contract::pass::BatchSize::Fixed(PassCount(size)), unrecorded,
      [&](contract::film::PassBatch batch) {
        batches.emplace_back(batch.first.Value(), batch.end.Value());
        return std::expected<void, std::string>();
      });
  EXPECT_TRUE(rendered.has_value());
  return batches;
}

// A full log keeps its first batches and still counts every batch. A log
// with room for 2 batches, handed 3, keeps the first 2 and counts all 3.
TEST(BatchLogTest, KeepsTheFirstBatchesOnceFull) {
  contract::pass::BatchLog log(base::quantity::BatchCount(2));
  log.Allocate();
  for (std::uint32_t first = 0; first < 3; ++first) {
    log.Record({.first = PassIndex(first),
                .passes = PassCount(1),
                .time = std::chrono::seconds(1)});
  }
  ASSERT_EQ(log.records().size(), 2U);
  EXPECT_EQ(log.records()[1].first, PassIndex(1));
  EXPECT_EQ(log.batches().Value(), 3U);
  EXPECT_EQ(log.passes(), PassCount(3));
  EXPECT_EQ(log.time(), std::chrono::seconds(3));
}

// A feed that hands out `passes` passes one batch at a time. Before every
// batch but the first, it calls the device's idle, then waits `wait`. A
// render node's feed waits for a block the same way.
class WaitingFeed final : public contract::pass::PassFeed {
 public:
  WaitingFeed(std::uint32_t passes, std::chrono::milliseconds wait)
      : end_(passes), wait_(wait) {}

  contract::film::PassBatch Take(PassCount size) override {
    const PassIndex first = next_;
    next_ = std::min(end_, next_ + size);
    return {.first = first, .end = next_};
  }

  contract::film::PassBatch TakeOrIdle(
      PassCount size, contract::pass::FeedIdle& idle) override {
    if (next_ > PassIndex(0) && next_ < end_) {
      idle.BeforeWait();
      std::this_thread::sleep_for(wait_);
    }
    return Take(size);
  }

 private:
  // The pass after the last the feed hands out.
  PassIndex end_;
  std::chrono::milliseconds wait_;
  // The next pass the feed hands out.
  PassIndex next_;
};

// A log that keeps no record still counts the batches, the passes its device
// rendered and the time it waited for its feed. A render node reports these
// for every device, whether or not the render keeps a trace of the batches.
// The case is 6 passes in batches of 2, with a wait before the second and
// third batch.
TEST(BatchLogTest, CountsThePassesAndTheWaitsForTheFeedWithoutRecording) {
  constexpr std::chrono::milliseconds kWait{20};
  WaitingFeed feed(6, kWait);
  contract::pass::PassCounter passes(SampleCount(6), feed);
  contract::pass::BatchLog unrecorded;
  int idles = 0;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      contract::pass::BatchSize::Fixed(PassCount(2)), unrecorded,
      [](contract::film::PassBatch /*batch*/) {
        return std::expected<void, std::string>();
      },
      [&idles] {
        ++idles;
        return std::expected<void, std::string>();
      });
  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(idles, 2);
  EXPECT_EQ(unrecorded.passes(), PassCount(6));
  EXPECT_EQ(unrecorded.batches().Value(), 3U);
  EXPECT_GE(unrecorded.waited(), 2 * kWait);
  EXPECT_TRUE(unrecorded.records().empty());
}

// The device's clock counts a wait while it lasts, so the live progress sees
// it before it ends. The feed waits 600 ms before the second batch. A read
// 300 ms into that wait already counts at least 200 ms of it. Once the wait
// ends, the clock has counted it whole, and counts no more.
TEST(BatchLogTest, TheDevicesClockCountsTheWaitInProgress) {
  constexpr std::chrono::milliseconds kWait{600};
  WaitingFeed feed(4, kWait);
  contract::pass::PassCounter passes(SampleCount(4), feed);
  contract::pass::BatchLog log;
  base::machine::WaitClock clock;
  log.CountWaitsIn(clock);
  std::atomic<std::int64_t> read_during{-1};
  std::jthread reader;
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      contract::pass::BatchSize::Fixed(PassCount(2)), log,
      [](contract::film::PassBatch /*batch*/) {
        return std::expected<void, std::string>();
      },
      [&reader, &clock, &read_during] {
        reader = std::jthread([&clock, &read_during] {
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
          read_during.store(
              clock.Total(std::chrono::steady_clock::now()).count());
        });
        return std::expected<void, std::string>();
      });
  reader.join();
  ASSERT_TRUE(rendered.has_value());
  EXPECT_GE(std::chrono::nanoseconds(read_during.load()),
            std::chrono::milliseconds(200));
  EXPECT_GE(clock.Total(std::chrono::steady_clock::now()), kWait);
  EXPECT_EQ(
      clock.Total(std::chrono::steady_clock::now() + std::chrono::seconds(10)),
      clock.Total(std::chrono::steady_clock::now()));
}

// A counter of its own makes no device wait. A log over 5 passes counts no
// time waited.
TEST(BatchLogTest, CountsNoWaitWithoutAFeed) {
  contract::pass::PassCounter passes(SampleCount(5));
  contract::pass::BatchLog unrecorded;
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(contract::pass::BatchSize::Fixed(PassCount(2)),
                          unrecorded, [](contract::film::PassBatch /*batch*/) {
                            return std::expected<void, std::string>();
                          });
  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(unrecorded.passes(), PassCount(5));
  EXPECT_EQ(unrecorded.waited(), std::chrono::steady_clock::duration{});
}

// The counter cuts the last batch at the samples per pixel, and takes each
// pass once. Batches of 4 over 10 passes are [0, 4), [4, 8) then [8, 10).
TEST(PassCounterTest, CutsTheLastBatchAtTheSamplesPerPixel) {
  contract::pass::PassCounter passes(SampleCount(10));

  EXPECT_EQ(TakeAll(passes, 4), (Batches{{0, 4}, {4, 8}, {8, 10}}));
  EXPECT_EQ(passes.taken(), PassCount(10));
}

// Batches that divide the samples per pixel stay whole. Batches of 4 over 8
// passes are [0, 4) then [4, 8).
TEST(PassCounterTest, TakesWholeBatchesWhenTheyDivideTheSamples) {
  contract::pass::PassCounter passes(SampleCount(8));

  EXPECT_EQ(TakeAll(passes, 4), (Batches{{0, 4}, {4, 8}}));
  EXPECT_EQ(passes.taken(), PassCount(8));
}

// A batch larger than the product is cut to the product. A batch of 16 over
// 3 passes is one batch of every pass.
TEST(PassCounterTest, CutsABatchLargerThanTheProduct) {
  contract::pass::PassCounter passes(SampleCount(3));

  EXPECT_EQ(TakeAll(passes, 16), (Batches{{0, 3}}));
}

// A product renders at least one sample, as a pixel needs one to have a
// value. A product of 0 passes renders 1.
TEST(PassCounterTest, CountsOnePassAtLeast) {
  contract::pass::PassCounter passes(SampleCount(0));

  EXPECT_EQ(passes.count(), PassCount(1));
  EXPECT_EQ(TakeAll(passes, 4), (Batches{{0, 1}}));
}

// An exhausted counter hands out nothing, however often it is asked. After
// both passes of 2 are taken, two more takes are empty.
TEST(PassCounterTest, TakesNothingOnceExhausted) {
  contract::pass::PassCounter passes(SampleCount(2));
  static_cast<void>(passes.Take(PassCount(2)));

  EXPECT_TRUE(passes.Take(PassCount(2)).IsEmpty());
  EXPECT_TRUE(passes.Take(PassCount(2)).IsEmpty());
  EXPECT_EQ(passes.taken(), PassCount(2));
}

// Devices that share a counter render every pass exactly once between them.
// Two devices, with batches of 3 and 16, each on its own thread, render
// 1000 passes.
TEST(PassCounterTest, GivesEachPassToOneDevice) {
  constexpr std::uint32_t kSamples = 1000;
  contract::pass::PassCounter passes(SampleCount{kSamples});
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

// The render stops at the first batch that fails. Pass 1 fails, so the
// counter never hands out pass 2.
TEST(PassCounterTest, StopsAtTheFirstBatchItFailsToRender) {
  contract::pass::PassCounter passes(SampleCount(3));
  Batches batches;
  contract::pass::BatchLog unrecorded;

  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      contract::pass::BatchSize::Fixed(PassCount(1)), unrecorded,
      [&](contract::film::PassBatch batch) {
        batches.emplace_back(batch.first.Value(), batch.end.Value());
        return batch.first == PassIndex(1)
                   ? std::expected<void, std::string>(
                         std::unexpected("pass 1 failed"))
                   : std::expected<void, std::string>();
      });

  ASSERT_FALSE(rendered.has_value());
  EXPECT_EQ(rendered.error(), "pass 1 failed");
  EXPECT_EQ(batches, (Batches{{0, 1}, {1, 2}}));
}

// The pixels of TwoPixels, and the floats of its one render var's plane.
constexpr std::size_t kPixels = 2;
constexpr std::size_t kMeans = 4;

// The layout of a film over a window of 2 × 1 pixels. It holds the count
// plane, 2 floats, then one 2-channel plane, 4 floats.
contract::film::FilmLayout TwoPixels() {
  contract::film::FilmLayout layout;
  layout.storage.at(0) = {
      .offset = contract::film::FilmFloatIndex(kPixels),
      .channels = base::quantity::ChannelCount(2),
      .source = contract::product::VarSource::kColor,
  };
  layout.count = contract::film::PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = contract::film::FilmFloatCount(kPixels + kMeans);
  return layout;
}

// The data window of the films: 2 × 1 pixels, one image tile.
constexpr contract::product::PixelWindow kWindow{.first = {0, 0},
                                                 .end = {2, 1}};

// The zone of the whole image of kWindow: its one image tile. So a pass of it
// is one pass of an image tile.
constexpr contract::product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// `ranges`, as passes of kZone.
contract::film::ZonePasses InZone(const contract::film::PassRanges& ranges) {
  return {kZone, ranges};
}

// TakeFilms of `films`, as passes of kZone: adds the passes taken to
// `ranges`, if not null, and returns how many they are.
PassCount TakeInZone(std::span<contract::film::HostFilm> films,
                     const contract::film::FilmLayout& layout,
                     const contract::film::FilmBuffers& into,
                     contract::film::PassRanges* ranges = nullptr) {
  contract::film::ZonePasses taken;
  const base::quantity::ImageTilePassTotal passes =
      contract::film::TakeFilms(films, layout, into, &taken);
  if (ranges != nullptr) {
    ranges->Add(taken.In(kZone));
  }
  return PassCount(static_cast<std::uint32_t>(passes.Value()));
}

// A 2-channel color render var whose render buffer is `buffer`.
contract::product::FilmVar ColorOf(std::span<float> buffer) {
  return {.source = contract::product::VarSource::kColor,
          .pixels = buffer,
          .channels = base::quantity::ChannelCount(2)};
}

// The render buffers of a film of TwoPixels: each pixel's count, and the
// color's means. Every float starts as `value`. The buffers never move,
// since `vars` views `color`.
struct Buffers {
  explicit Buffers(float value)
      : counts(kPixels, value), color(kMeans, value), vars{ColorOf(color)} {}
  Buffers(const Buffers&) = delete;
  Buffers& operator=(const Buffers&) = delete;
  Buffers(Buffers&&) = delete;
  Buffers& operator=(Buffers&&) = delete;
  ~Buffers() = default;

  // The buffers as a merge writes them.
  [[nodiscard]] contract::film::FilmBuffers View() {
    return {.counts = counts, .vars = vars};
  }

  std::vector<float> counts;
  std::vector<float> color;
  std::array<contract::product::FilmVar, 1> vars;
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
void WriteFilm(contract::film::HostFilm& film,
               const std::array<float, kPixels>& counts,
               const std::vector<float>& means, std::uint32_t passes) {
  const std::vector<float> floats = FilmOf(counts, means);
  const auto written = film.Write(
      TwoPixels(), InZone(contract::film::PassRanges{Passes(0, passes)}),
      [&](std::span<float> into) {
        std::ranges::copy(floats, into.begin());
        return std::expected<void, base::core::Error>();
      });
  EXPECT_TRUE(written.has_value());
}

// Writes `means`, the mean of `passes` passes in each pixel, into `film`.
void WriteFilm(contract::film::HostFilm& film, const std::vector<float>& means,
               std::uint32_t passes) {
  const auto count = static_cast<float>(passes);
  WriteFilm(film, {count, count}, means, passes);
}

// The merge weighs each film by its passes. A film of 1 pass of value 4 and
// a film of 3 passes of value 0 hold 4 samples, whose mean is 1.
TEST(TakeFilmsTest, WeighsEachFilmByItsPasses) {
  std::array<contract::film::HostFilm, 2> films;
  WriteFilm(films.at(0), {4.0F, 4.0F, 8.0F, -4.0F}, 1);
  WriteFilm(films.at(1), {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeInZone(films, TwoPixels(), buffers.View()), PassCount(4));

  EXPECT_EQ(buffers.color, (std::vector<float>{1.0F, 1.0F, 2.0F, -1.0F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{4.0F, 4.0F}));
}

// The merge weighs each pixel by its own counts, and sums the counts. In the
// case, each pixel's count is 4:
//
//   first pixel   1 sample of 4, 3 samples of 0   mean 1
//   second pixel  3 samples of 4, 1 sample of 0   mean 3
TEST(TakeFilmsTest, WeighsEachPixelByItsCount) {
  std::array<contract::film::HostFilm, 2> films;
  WriteFilm(films.at(0), {1.0F, 3.0F}, {4.0F, 8.0F, 4.0F, 8.0F}, 3);
  WriteFilm(films.at(1), {3.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeInZone(films, TwoPixels(), buffers.View()), PassCount(6));

  EXPECT_EQ(buffers.color, (std::vector<float>{1.0F, 2.0F, 3.0F, 6.0F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{4.0F, 4.0F}));
}

// The merge leaves out a device that took no pass, whatever its device film
// holds. The merge is then the other film, bit for bit.
TEST(TakeFilmsTest, LeavesOutAFilmOfNoPass) {
  std::array<contract::film::HostFilm, 3> films;
  WriteFilm(films.at(0), {9.0F, 9.0F, 9.0F, 9.0F}, 0);
  WriteFilm(films.at(1), {0.1F, 0.2F, 0.3F, 0.4F}, 5);
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeInZone(films, TwoPixels(), buffers.View()), PassCount(5));

  EXPECT_EQ(buffers.color, (std::vector<float>{0.1F, 0.2F, 0.3F, 0.4F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{5.0F, 5.0F}));
}

// A merge of no pass leaves the render buffers as they were. Two empty
// films leave every float at -1.
TEST(TakeFilmsTest, LeavesTheBuffersWithoutAnyPass) {
  std::array<contract::film::HostFilm, 2> films;
  Buffers buffers(-1.0F);

  EXPECT_EQ(TakeInZone(films, TwoPixels(), buffers.View()), PassCount(0));

  EXPECT_EQ(buffers.color, std::vector<float>(kMeans, -1.0F));
  EXPECT_EQ(buffers.counts, std::vector<float>(kPixels, -1.0F));
}

// A take empties the films. A second take finds no pass, and leaves the
// render buffers as the first take left them.
TEST(TakeFilmsTest, TakesEachFilmOnce) {
  std::array<contract::film::HostFilm, 2> films;
  WriteFilm(films.at(0), {4.0F, 4.0F, 8.0F, -4.0F}, 1);
  WriteFilm(films.at(1), {0.0F, 0.0F, 0.0F, 0.0F}, 3);
  Buffers buffers(-1.0F);
  ASSERT_EQ(TakeInZone(films, TwoPixels(), buffers.View()), PassCount(4));

  EXPECT_EQ(TakeInZone(films, TwoPixels(), buffers.View()), PassCount(0));

  EXPECT_EQ(buffers.color, (std::vector<float>{1.0F, 1.0F, 2.0F, -1.0F}));
  EXPECT_EQ(buffers.counts, (std::vector<float>{4.0F, 4.0F}));
}

// The merge takes the films in their order. The same films in the same
// order give the same bits. The first film's values start the running mean.
TEST(TakeFilmsTest, MergesTheFilmsInTheirOrder) {
  const std::vector<float> first = {0.1F, 0.7F, 1.3F, 2.9F};
  const std::vector<float> second = {0.3F, 0.11F, 5.0F, 0.01F};
  const std::vector<float> third = {7.0F, 0.33F, 0.2F, 1.7F};
  const auto merged =
      [&](const std::array<const std::vector<float>*, 3>& order) {
        std::array<contract::film::HostFilm, 3> films;
        WriteFilm(films.at(0), *order.at(0), 3);
        WriteFilm(films.at(1), *order.at(1), 5);
        WriteFilm(films.at(2), *order.at(2), 7);
        Buffers buffers(0.0F);
        static_cast<void>(TakeInZone(films, TwoPixels(), buffers.View()));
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

// A copy that fails leaves the film with no pass, so the merge skips it. A
// film of 4 passes holds 0 after a failed copy.
TEST(HostFilmTest, HoldsNoPassAfterAFailedCopy) {
  contract::film::HostFilm film;
  WriteFilm(film, {1.0F, 2.0F, 3.0F, 4.0F}, 4);

  const auto written = film.Write(
      TwoPixels(), InZone(contract::film::PassRanges{Passes(0, 8)}),
      [](std::span<float>) {
        return std::expected<void, base::core::Error>(
            std::unexpected(base::core::Error(
                base::core::ErrorCode::kUnavailable, "copy failed")));
      });

  EXPECT_FALSE(written.has_value());
  base::quantity::ImageTilePassTotal passes(1);
  film.Read(
      [&](const contract::film::FilmView& view) { passes = view.passes; });
  EXPECT_EQ(passes, base::quantity::ImageTilePassTotal(0));
}

// Every copy request is numbered, from 1. Two requests are numbered 1 and
// 2.
TEST(CopyRequestTest, NumbersEveryRequest) {
  contract::product::CopyRequest copies;
  EXPECT_EQ(copies.generation(), contract::product::CopyRequestCount(0));
  copies.Raise();
  EXPECT_EQ(copies.generation(), contract::product::CopyRequestCount(1));
  copies.Raise();
  EXPECT_EQ(copies.generation(), contract::product::CopyRequestCount(2));
}

// Pass ranges that touch merge into one, whatever the order they come in.
// Their passes count once each.
TEST(PassRangesTest, MergesTouchingRangesInAnyOrder) {
  contract::film::PassRanges ranges;
  ranges.Add(Passes(8, 12));
  ranges.Add(Passes(0, 4));
  ranges.Add(Passes(4, 6));
  ranges.Add(Passes(20, 22));

  EXPECT_EQ(ranges.passes(), PassCount(12));
  EXPECT_EQ(ranges, (contract::film::PassRanges{Passes(0, 6), Passes(8, 12),
                                                Passes(20, 22)}));
  ranges.Add(Passes(6, 8));
  EXPECT_EQ(ranges,
            (contract::film::PassRanges{Passes(0, 12), Passes(20, 22)}));
}

// A hand-off's memory follows the pass ranges its device film gains, batch
// after batch, not the passes asked for
// (docs/adr/0003-no-allocations-on-the-hot-path.md). A product may ask for
// any samples per pixel the protocol carries. That is far more ranges than a
// machine could hold. Here the product asks for 2³² − 1 passes. A hand-off
// that made room for each would run out of memory. The host's film gets the
// ranges the device rendered.
TEST(FilmHandOffTest, HoldsRoomForTheRangesItGainsNotThePassesAskedFor) {
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.samples_per_pixel = SampleCount(0xFFFFFFFFU);
  contract::film::HostFilm host;
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);
  const auto copy = [](std::span<float> into) {
    std::ranges::fill(into, 0.5F);
    return std::expected<void, base::core::Error>();
  };

  // The batches of one device of three, which take turns.
  for (const contract::film::PassBatch batch :
       {Passes(0, 4), Passes(12, 16), Passes(24, 28)}) {
    ASSERT_TRUE(hand_off.AfterBatch(batch, copy).has_value());
  }

  ASSERT_TRUE(hand_off.AtTheEnd(copy).has_value());

  contract::film::PassRanges ranges;
  host.Read([&](const contract::film::FilmView& view) {
    if (view.ranges != nullptr) {
      ranges = view.ranges->In(kZone);
    }
  });
  EXPECT_EQ(ranges, (contract::film::PassRanges{Passes(0, 4), Passes(12, 16),
                                                Passes(24, 28)}));
}

// A film schedule that never finds a partial film due. The test raises the
// copy request itself.
class Unscheduled final : public contract::product::FilmSchedule {
 public:
  void AfterBatch() override {}
  void AfterHandOver() override {}
};

// Copies 0.5 into every float of a film.
std::expected<void, base::core::Error> CopyHalves(std::span<float> into) {
  std::ranges::fill(into, 0.5F);
  return {};
}

// A copy that fails, as a GPU that fails as it copies its film does.
std::expected<void, base::core::Error> CopyFails(std::span<float> /*into*/) {
  return std::unexpected(
      base::core::Error(base::core::ErrorCode::kUnavailable, "copy failed"));
}

// A device that fails loses the passes since its last hand-over, and the
// batch it was rendering. The case is a device on a render node:
//
//   passes      what happens                      after the failure
//   [0, 4)      rendered                          the host has them
//   [4, 8)      rendered, then a hand-over        the host has them
//   [8, 10)     rendered                          lost, counted finished
//   [10, 12)    the device fails on them          lost, not finished
//
// The feed had counted [8, 10) as finished. So the loss says how many of its
// passes that is: 2.
TEST(FilmHandOffTest, LosesThePassesSinceItsLastHandOverAndTheBatchItFailed) {
  contract::product::CopyRequest copies;
  Unscheduled schedule;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.samples_per_pixel = SampleCount(16);
  frame.copies = &copies;
  frame.partial_films = &schedule;
  contract::film::HostFilm host;
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);

  hand_off.Rendering(Passes(0, 4));
  ASSERT_TRUE(hand_off.AfterBatch(Passes(0, 4), CopyHalves).has_value());
  copies.Raise();
  hand_off.Rendering(Passes(4, 8));
  ASSERT_TRUE(hand_off.AfterBatch(Passes(4, 8), CopyHalves).has_value());
  hand_off.Rendering(Passes(8, 10));
  ASSERT_TRUE(hand_off.AfterBatch(Passes(8, 10), CopyHalves).has_value());
  hand_off.Rendering(Passes(10, 12));

  const contract::film::LostPasses lost = hand_off.Lost();
  EXPECT_EQ(lost.ranges.In(kZone), (contract::film::PassRanges{Passes(8, 12)}));
  EXPECT_EQ(lost.finished, base::quantity::ImageTilePassTotal(2));
}

// A hand-over that fails loses the passes of the film it would have handed
// over, the batch just rendered among them. The device renders passes [0, 4),
// then [4, 6), after which its hand-over fails. It loses [0, 6). Its feed
// counted only [0, 4) as finished: the failure came before the feed heard of
// [4, 6).
TEST(FilmHandOffTest, AFailedHandOverLosesTheFilmItWouldHaveHandedOver) {
  contract::product::CopyRequest copies;
  Unscheduled schedule;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.samples_per_pixel = SampleCount(16);
  frame.copies = &copies;
  frame.partial_films = &schedule;
  contract::film::HostFilm host;
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);

  hand_off.Rendering(Passes(0, 4));
  ASSERT_TRUE(hand_off.AfterBatch(Passes(0, 4), CopyHalves).has_value());
  copies.Raise();
  hand_off.Rendering(Passes(4, 6));
  ASSERT_FALSE(hand_off.AfterBatch(Passes(4, 6), CopyFails).has_value());

  const contract::film::LostPasses lost = hand_off.Lost();
  EXPECT_EQ(lost.ranges.In(kZone), (contract::film::PassRanges{Passes(0, 6)}));
  EXPECT_EQ(lost.finished, base::quantity::ImageTilePassTotal(4));
}

// Off a render node, a device copies its film and keeps its passes. The
// passes of the copy the host holds are not lost. The device renders passes
// [0, 4), copies its film after [4, 8), then fails on [8, 12). It loses
// [8, 12) alone.
TEST(FilmHandOffTest, KeepsThePassesOfTheCopyTheHostHolds) {
  contract::product::CopyRequest copies;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.samples_per_pixel = SampleCount(16);
  frame.copies = &copies;
  contract::film::HostFilm host;
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);

  hand_off.Rendering(Passes(0, 4));
  ASSERT_TRUE(hand_off.AfterBatch(Passes(0, 4), CopyHalves).has_value());
  copies.Raise();
  hand_off.Rendering(Passes(4, 8));
  ASSERT_TRUE(hand_off.AfterBatch(Passes(4, 8), CopyHalves).has_value());
  hand_off.Rendering(Passes(8, 12));

  const contract::film::LostPasses lost = hand_off.Lost();
  EXPECT_EQ(lost.ranges.In(kZone), (contract::film::PassRanges{Passes(8, 12)}));
  EXPECT_EQ(lost.finished, base::quantity::ImageTilePassTotal(0));
}

// A stopped counter hands out no more passes. A device's loop ends after the
// batch it renders, whatever passes are left. The case stops after 8 of 64
// passes.
TEST(PassCounterTest, HandsOutNothingOnceStopped) {
  contract::pass::PassCounter passes(SampleCount(64));
  contract::pass::BatchLog unrecorded;
  PassCount taken;
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(contract::pass::BatchSize::Fixed(PassCount(4)),
                          unrecorded, [&](contract::film::PassBatch batch) {
                            taken += batch.size();
                            if (taken == PassCount(8)) {
                              passes.Stop();
                            }
                            return std::expected<void, std::string>();
                          });

  EXPECT_TRUE(rendered.has_value());
  EXPECT_EQ(taken, PassCount(8));
  EXPECT_TRUE(passes.IsStopped());
  EXPECT_TRUE(passes.Take(PassCount(1)).IsEmpty());
}

// The sample of `pass` at `value`, one of a film's means. Samples differ
// from pass to pass, so a mean tells which passes it averages.
float SampleOf(std::uint32_t pass, std::size_t value) {
  return static_cast<float>((pass * 7U) % 13U) + static_cast<float>(value);
}

// Renders `batch` into `film`, a film of TwoPixels that holds `held` passes,
// as a device does. Each mean becomes the running mean of SampleOf over its
// passes. Each pixel's count becomes the passes the film then holds.
void RenderBatch(std::vector<float>& film, PassCount held,
                 contract::film::PassBatch batch) {
  const std::span<float> means = std::span(film).subspan(kPixels);
  for (std::uint32_t pass = batch.first.Value(); pass < batch.end.Value();
       ++pass) {
    const contract::film::PassCounts counts{
        .before =
            base::quantity::SamplesIn(held + (PassIndex(pass) - batch.first)),
        .batch = SampleCount(1),
    };
    for (std::size_t value = 0; value < means.size(); ++value) {
      means[value] = contract::film::UpdateMean(means[value],
                                                SampleOf(pass, value), counts);
    }
  }
  std::ranges::fill(std::span(film).first(kPixels),
                    static_cast<float>((held + batch.size()).Value()));
}

// The pass ranges of a take are exactly the passes its means average. Two
// devices render while the host raises copy requests and takes whatever
// copies the films hold. Each take holds as many passes as its ranges, and
// the mean of SampleOf over them. Together the takes hold every pass.
TEST(TakeFilmsTest, GivesTheRangesOfTheMeansItTakesWhileDevicesRender) {
  constexpr std::uint32_t kPasses = 4096;
  contract::pass::PassCounter passes(SampleCount{kPasses});
  contract::product::CopyRequest copies;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.copies = &copies;
  std::array<contract::film::HostFilm, 2> films;
  const contract::film::FilmLayout layout = TwoPixels();
  const auto device = [&](contract::film::HostFilm& host, std::uint32_t size) {
    contract::film::FilmHandOff hand_off(frame, layout, host);
    std::vector<float> film(layout.floats.Value(), 0.0F);
    contract::pass::BatchLog unrecorded;
    const auto copy = [&](std::span<float> into) {
      std::ranges::copy(film, into.begin());
      return std::expected<void, base::core::Error>();
    };
    const std::expected<void, base::core::Error> rendered = passes.ForEachBatch(
        contract::pass::BatchSize::Fixed(PassCount(size)), unrecorded,
        [&](contract::film::PassBatch batch)
            -> std::expected<void, base::core::Error> {
          RenderBatch(film, hand_off.passes(), batch);
          return hand_off.AfterBatch(batch, copy);
        });
    EXPECT_TRUE(rendered.has_value());
    EXPECT_TRUE(hand_off.AtTheEnd(copy).has_value());
  };
  // Every pass a take gave.
  contract::film::PassRanges all;
  // Checks the take of what the films hold now.
  const auto check = [&] {
    Buffers buffers(0.0F);
    const std::vector<float>& buffer = buffers.color;
    contract::film::PassRanges ranges;
    const PassCount taken = TakeInZone(films, layout, buffers.View(), &ranges);
    ASSERT_EQ(ranges.passes(), taken);
    all.Add(ranges);
    const std::uint32_t merged = taken.Value();
    if (merged == 0) {
      return;
    }
    EXPECT_EQ(buffers.counts,
              std::vector<float>(kPixels, static_cast<float>(merged)));
    for (std::size_t value = 0; value < kMeans; ++value) {
      double sum = 0.0;
      for (const contract::film::PassBatch& range : ranges.ranges()) {
        for (std::uint32_t pass = range.first.Value(); pass < range.end.Value();
             ++pass) {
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
  EXPECT_EQ(all, (contract::film::PassRanges{Passes(0, kPasses)}));
}

// Says when a partial film is due, to the devices of a test. It calls `ask`
// after every `every`th batch of any device. After a device hands its
// device film over, it calls `take` to take the partial film at once.
class EveryFewBatches final : public contract::product::FilmSchedule {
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
double MeanOf(const contract::film::PassRanges& ranges, std::size_t value) {
  double sum = 0.0;
  for (const contract::film::PassBatch& range : ranges.ranges()) {
    for (std::uint32_t pass = range.first.Value(); pass < range.end.Value();
         ++pass) {
      sum += static_cast<double>(SampleOf(pass, value));
    }
  }
  return sum / static_cast<double>(ranges.passes().Value());
}

// Partial films fold to the mean of every pass, weighted by their counts. Two
// devices of a render node render a product. Each hands its device film over
// whole, and starts again at zero passes. The test asks for a partial film
// every 7 batches, where a render node asks at regular times. It takes the
// partial film once a device hands its device film over. The case checks that:
//
// - each partial film holds the mean of SampleOf over exactly its passes;
// - the coordinator node's fold of them all, in the order they come, holds
//   every pass once;
// - the fold holds the mean of SampleOf over every pass, up to the rounding
//   of the merges.
TEST(PartialFilmsTest, FoldToTheMeanOfEveryPassWeightedByTheirCounts) {
  constexpr std::uint32_t kPasses = 4096;
  contract::pass::PassCounter passes(SampleCount{kPasses});
  contract::product::CopyRequest requests;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.copies = &requests;
  std::array<contract::film::HostFilm, 2> films;
  const contract::film::FilmLayout layout = TwoPixels();
  std::vector<float> buffer(kMeans, 0.0F);
  const std::array vars = {ColorOf(buffer)};
  contract::pass::PartialFilms partial(films, layout, vars, requests);
  const auto device = [&](contract::film::HostFilm& host, std::uint32_t size) {
    contract::film::FilmHandOff hand_off(frame, layout, host);
    std::vector<float> film(layout.floats.Value(), -1.0F);
    contract::pass::BatchLog unrecorded;
    const auto copy = [&](std::span<float> into) {
      std::ranges::copy(film, into.begin());
      return std::expected<void, base::core::Error>();
    };
    const std::expected<void, base::core::Error> rendered = passes.ForEachBatch(
        contract::pass::BatchSize::Fixed(PassCount(size)), unrecorded,
        [&](contract::film::PassBatch batch)
            -> std::expected<void, base::core::Error> {
          RenderBatch(film, hand_off.passes(), batch);
          return hand_off.AfterBatch(batch, copy);
        });
    EXPECT_TRUE(rendered.has_value());
    EXPECT_TRUE(hand_off.AtTheEnd(copy).has_value());
  };
  // The product film, and the passes it holds, which the devices'
  // threads fold into, one at a time.
  std::mutex folding;
  Buffers folded(0.0F);
  contract::film::PassRanges folded_ranges;
  base::quantity::ImageTilePassTotal folded_passes;
  std::uint64_t partial_films = 0;
  const contract::pass::FilmSink send =
      [&](const contract::film::FilmBuffers& film,
          const contract::film::ZonePasses& zone_ranges) {
        const contract::film::PassRanges ranges = zone_ranges.In(kZone);
        const std::scoped_lock lock(folding);
        ++partial_films;
        ASSERT_EQ(film.vars.size(), 1U);
        for (const float count : film.counts) {
          EXPECT_EQ(count, static_cast<float>(ranges.passes().Value()));
        }
        for (std::size_t value = 0; value < kMeans; ++value) {
          EXPECT_NEAR(film.vars.front().pixels[value], MeanOf(ranges, value),
                      1e-3);
        }
        contract::film::PassRanges all = folded_ranges;
        all.Add(ranges);
        EXPECT_EQ(all.passes(), folded_ranges.passes() + ranges.passes())
            << "a pass in two partial films";
        folded_ranges = all;
        // The film as it goes on the wire: its counts, then its one plane.
        std::vector<float> floats(film.counts.begin(), film.counts.end());
        floats.insert(floats.end(), film.vars.front().pixels.begin(),
                      film.vars.front().pixels.end());
        folded_passes += contract::film::MergeFilm(
            {.means = floats,
             .passes =
                 base::quantity::ImageTilePassTotal(ranges.passes().Value())},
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
  EXPECT_EQ(folded_passes, base::quantity::ImageTilePassTotal(kPasses));
  EXPECT_EQ(folded_ranges, (contract::film::PassRanges{Passes(0, kPasses)}));
  EXPECT_EQ(folded.counts,
            std::vector<float>(kPixels, static_cast<float>(kPasses)));
  for (std::size_t value = 0; value < kMeans; ++value) {
    EXPECT_NEAR(folded.color.at(value), MeanOf(folded_ranges, value), 1e-3);
  }
}

// The host adds each hand-over to the film it holds, weighting each pixel by
// its counts. A device hands its device film over twice before the host
// takes it. The host holds one film of both, and the take leaves it empty.
TEST(HostFilmTest, AddsAHandOverToWhatItHolds) {
  contract::film::HostFilm film;
  // A film of `passes` passes in each pixel, every mean `value`.
  const auto filled = [](float passes, float value) {
    return [passes, value](std::span<float> into) {
      std::ranges::fill(into.first(kPixels), passes);
      std::ranges::fill(into.subspan(kPixels), value);
      return std::expected<void, base::core::Error>();
    };
  };
  ASSERT_TRUE(film.Add(TwoPixels(),
                       InZone(contract::film::PassRanges{Passes(0, 1)}),
                       filled(1.0F, 4.0F))
                  .has_value());
  ASSERT_TRUE(film.Add(TwoPixels(),
                       InZone(contract::film::PassRanges{Passes(1, 4)}),
                       filled(3.0F, 0.0F))
                  .has_value());
  std::vector<float> means;
  contract::film::PassRanges ranges;
  film.Take([&](const contract::film::FilmView& view) {
    means.assign(view.means.begin(), view.means.end());
    ranges = view.ranges->In(kZone);
  });
  base::quantity::ImageTilePassTotal left(1);
  film.Read([&](const contract::film::FilmView& view) { left = view.passes; });

  EXPECT_EQ(means, FilmOf({4.0F, 4.0F}, std::vector<float>(kMeans, 1.0F)));
  EXPECT_EQ(ranges, (contract::film::PassRanges{Passes(0, 4)}));
  EXPECT_EQ(left, base::quantity::ImageTilePassTotal(0));
}

// A device copies its device film once per copy request, after the batch
// that follows the request. A batch with no new request copies nothing.
TEST(FilmHandOffTest, CopiesOncePerRequestItAnswers) {
  contract::product::CopyRequest copies;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.copies = &copies;
  contract::film::HostFilm host;
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);
  int copied = 0;
  const auto copy = [&copied](std::span<float> into) {
    ++copied;
    std::ranges::fill(into, 1.0F);
    return std::expected<void, base::core::Error>();
  };

  ASSERT_TRUE(hand_off.AfterBatch(Passes(0, 2), copy).has_value());
  const int unasked = copied;
  copies.Raise();
  ASSERT_TRUE(hand_off.AfterBatch(Passes(2, 4), copy).has_value());
  const int answered = copied;
  ASSERT_TRUE(hand_off.AfterBatch(Passes(4, 6), copy).has_value());

  EXPECT_EQ(unasked, 0);
  EXPECT_EQ(answered, 1);
  EXPECT_EQ(copied, 1);
}

// A resumed counter hands out the passes after those its checkpoint holds. In
// a product of 10 passes whose checkpoint holds the first 6, it hands out the
// other 4, from pass 6.
TEST(ResumedPassCounterTest, TakesThePassesAfterAHeldStart) {
  contract::pass::PassCounter passes(
      SampleCount(10), contract::film::PassRanges{Passes(0, 6)}, nullptr);

  EXPECT_EQ(TakeAll(passes, 3), (Batches{{6, 9}, {9, 10}}));
  EXPECT_EQ(passes.taken(), PassCount(10));
}

// A resumed counter hands out the gaps between the ranges its checkpoint holds,
// in batches that never span a held pass. A checkpoint written before a crash
// leaves such gaps: the batches that were on their way. The case holds [0, 4)
// and [8, 12) of 16 passes, and takes batches of 3. Once the gaps are taken,
// every pass reads as taken.
TEST(ResumedPassCounterTest, TakesTheGapsWithoutSpanningAHeldPass) {
  contract::pass::PassCounter passes(
      SampleCount(16), contract::film::PassRanges{Passes(0, 4), Passes(8, 12)},
      nullptr);

  EXPECT_EQ(TakeAll(passes, 3), (Batches{{4, 7}, {7, 8}, {12, 15}, {15, 16}}));
  EXPECT_EQ(passes.taken(), PassCount(16));
}

// A product that its checkpoint holds whole renders no pass. The counter
// hands out nothing.
TEST(ResumedPassCounterTest, TakesNothingWhenEveryPassIsHeld) {
  contract::pass::PassCounter passes(
      SampleCount(8), contract::film::PassRanges{Passes(0, 8)}, nullptr);

  EXPECT_EQ(TakeAll(passes, 4), Batches{});
  EXPECT_EQ(passes.taken(), PassCount(8));
}

// The passes of the resume tests' product, enough for many batches of each
// device.
constexpr std::uint32_t kResumedPasses = 2048;

// How often each pass of the resume tests' product reached a film.
using Tally = std::array<std::atomic<int>, kResumedPasses>;

// The mean of SampleOf over every pass of the resume tests' product, at
// `value`. It is what a run that never stopped merges, computed apart from
// any film.
double EveryPassMean(std::size_t value) {
  double sum = 0.0;
  for (std::uint32_t pass = 0; pass < kResumedPasses; ++pass) {
    sum += static_cast<double>(SampleOf(pass, value));
  }
  return sum / kResumedPasses;
}

// When the devices of a run stop its counter, as a run that suspends does.
// They stop it after `batches` batches, rendered by all of them together. So
// the stop does not depend on which device's thread starts first.
struct StopAfter {
  // The batches after which the counter stops. By default it never stops.
  int batches = std::numeric_limits<int>::max();
  // The batches the devices have rendered so far.
  std::atomic<int> rendered{0};
};

// Renders batches of `size` from `passes` into `film`, as a device does. The
// film holds the mean of SampleOf over the passes rendered, with their pass
// ranges. Counts each pass into `tally`, and stops the counter as `stop`
// says.
void RenderResumed(contract::pass::PassCounter& passes,
                   contract::film::HostFilm& film, Tally& tally,
                   std::uint32_t size, StopAfter& stop) {
  const contract::film::FilmLayout layout = TwoPixels();
  std::vector<double> sums(kMeans, 0.0);
  contract::film::PassRanges ranges;
  contract::pass::BatchLog unrecorded;
  const std::expected<void, std::string> result = passes.ForEachBatch(
      contract::pass::BatchSize::Fixed(PassCount(size)), unrecorded,
      [&](contract::film::PassBatch batch) {
        for (std::uint32_t pass = batch.first.Value(); pass < batch.end.Value();
             ++pass) {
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
  EXPECT_TRUE(film.Write(layout, InZone(ranges),
                         [&](std::span<float> into) {
                           const auto count =
                               static_cast<double>(ranges.passes().Value());
                           std::ranges::fill(into.first(kPixels),
                                             static_cast<float>(count));
                           std::ranges::transform(
                               sums, into.subspan(kPixels).begin(),
                               [count](double sum) {
                                 return static_cast<float>(sum / count);
                               });
                           return std::expected<void, base::core::Error>();
                         })
                  .has_value());
}

// Writes a checkpoint's film, as a resumed product holds it. Its means are
// `means`, which average the passes of `held`.
void WriteHeld(contract::film::HostFilm& film, const std::vector<float>& means,
               const contract::film::PassRanges& held) {
  const auto count = static_cast<float>(held.passes().Value());
  const std::vector<float> floats = FilmOf({count, count}, means);
  EXPECT_TRUE(film.Write(TwoPixels(), InZone(held),
                         [&](std::span<float> into) {
                           std::ranges::copy(floats, into.begin());
                           return std::expected<void, base::core::Error>();
                         })
                  .has_value());
}

// Resumes the product whose checkpoint's film holds `means`, the mean of the
// passes of `held`. The steps:
//
// 1. Two devices render the passes the checkpoint does not hold, and count
//    each pass into `tally`.
// 2. The merge takes their films with the checkpoint's film, as one more film.
//
// Returns the merged means, and adds the passes merged to `merged`.
std::vector<float> Resume(const std::vector<float>& means,
                          const contract::film::PassRanges& held, Tally& tally,
                          contract::film::PassRanges& merged) {
  contract::pass::PassCounter passes(SampleCount(kResumedPasses), held,
                                     nullptr);
  std::array<contract::film::HostFilm, 3> films;
  WriteHeld(films.at(2), means, held);
  StopAfter never;
  {
    const std::jthread first(
        [&] { RenderResumed(passes, films.at(0), tally, 3, never); });
    const std::jthread second(
        [&] { RenderResumed(passes, films.at(1), tally, 5, never); });
  }
  Buffers buffers(0.0F);
  static_cast<void>(TakeInZone(films, TwoPixels(), buffers.View(), &merged));
  return buffers.color;
}

// Checks a resumed product's merge:
//
// - every pass reached it exactly once, either in `held`, the checkpoint's,
//   or among those `tally` counted after;
// - `merged` is every pass;
// - `means` are those of a run that never stopped.
void ExpectEveryPassOnce(const Tally& tally,
                         const contract::film::PassRanges& held,
                         const contract::film::PassRanges& merged,
                         const std::vector<float>& means) {
  for (std::uint32_t pass = 0; pass < kResumedPasses; ++pass) {
    const int after = tally.at(pass).load();
    const bool was_held = std::ranges::any_of(
        held.ranges(), [pass](const contract::film::PassBatch& range) {
          return range.first <= PassIndex(pass) && PassIndex(pass) < range.end;
        });
    EXPECT_EQ(after, was_held ? 0 : 1) << "pass " << pass;
  }
  EXPECT_EQ(merged, (contract::film::PassRanges{Passes(0, kResumedPasses)}));
  for (std::size_t value = 0; value < means.size(); ++value) {
    const double expected = EveryPassMean(value);
    EXPECT_NEAR(means.at(value), expected, expected * 1e-5) << value;
  }
}

// A suspended product resumes to the image of a run that never stopped. Two
// devices render until the counter stops after 40 batches. Their merged
// films become the checkpoint. The resumed run renders every other pass
// once, and merges into the image of a run that never stopped.
TEST(ResumeTest, ASuspendedProductResumesToTheImageOfOneThatNeverStopped) {
  contract::pass::PassCounter first(SampleCount{kResumedPasses});
  std::array<contract::film::HostFilm, 2> suspended;
  Tally before{};
  StopAfter suspend{.batches = 40};
  {
    const std::jthread one(
        [&] { RenderResumed(first, suspended.at(0), before, 3, suspend); });
    const std::jthread other(
        [&] { RenderResumed(first, suspended.at(1), before, 5, suspend); });
  }
  Buffers checkpoint(0.0F);
  contract::film::PassRanges held;
  static_cast<void>(
      TakeInZone(suspended, TwoPixels(), checkpoint.View(), &held));
  ASSERT_GT(held.passes(), PassCount(0));
  ASSERT_LT(held.passes(), PassCount(kResumedPasses));

  Tally after{};
  contract::film::PassRanges merged;
  const std::vector<float> means =
      Resume(checkpoint.color, held, after, merged);

  ExpectEveryPassOnce(after, held, merged, means);
}

// A crashed product resumes to the image of a run that never stopped. A
// crash's periodic checkpoint misses the batches its devices were rendering,
// so its passes have gaps. The resumed product renders each missing pass
// once, between and after the held ranges.
TEST(ResumeTest, ACrashedProductResumesToTheImageOfOneThatNeverStopped) {
  const contract::film::PassRanges held{
      Passes(0, 300),
      Passes(305, 900),
      Passes(911, 1200),
  };
  std::vector<float> checkpoint(kMeans, 0.0F);
  for (std::size_t value = 0; value < checkpoint.size(); ++value) {
    double sum = 0.0;
    for (const contract::film::PassBatch& range : held.ranges()) {
      for (std::uint32_t pass = range.first.Value(); pass < range.end.Value();
           ++pass) {
        sum += static_cast<double>(SampleOf(pass, value));
      }
    }
    checkpoint.at(value) =
        static_cast<float>(sum / static_cast<double>(held.passes().Value()));
  }

  Tally after{};
  contract::film::PassRanges merged;
  const std::vector<float> means = Resume(checkpoint, held, after, merged);

  ExpectEveryPassOnce(after, held, merged, means);
}

}  // namespace
}  // namespace umbra::device::pipeline
