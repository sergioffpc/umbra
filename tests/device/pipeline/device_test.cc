// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what the devices of a render share: the log of each device's
// batches, the hand-off of each device's film to the host, and the merge of
// those films (include/umbra/device/pipeline/device.h). The owner files are
// include/umbra/contract/pass/batch_log.h,
// include/umbra/contract/film/film_hand_off.h and
// include/umbra/contract/film/host_film.h.
//
// An image is right when every sample pass counts in it exactly once. A pass
// that is missing leaves the pixels with fewer samples than asked for. A pass
// that counts twice weighs its samples too much. So most tests number the
// passes, and follow each number from the device to the merged film. The
// properties:
//
// - Batch log. It counts every batch, pass and wait of its device, even when it
//   keeps no record of the batches. A render node reports these figures for
//   every device.
// - Merge. Each pixel gets the mean of the films' means, weighted by their
//   counts of that pixel, which is the mean of all its samples. Each count is
//   the sum of the films' counts. A device that rendered nothing is left out.
//   The films merge in a fixed order, so the same films give the same bits.
// - Merge while the devices render. It reads the copies of the device films,
//   and the passes that it gives in each image tile are exactly the passes
//   that its means average there.
// - Hand-off. It answers each copy request once. Its memory follows the zones
//   that the device film gains, never the samples per pixel asked for, which
//   may be more than a machine holds.
// - Failure. A device that fails loses exactly the passes it took that no film
//   of the host holds. Its feed hands those passes out again.
// - Partial films. On a render node, a device hands its film over whole, and
//   starts again at zero passes. Each partial film taken while the devices
//   render holds the mean of exactly its passes, and each pass is in one
//   partial film only. Folding them all, in the order they come, gives the
//   mean of every pass.
//
// The tests write a range of passes as [first, end), where `end` is the pass
// after the last: [0, 4) is passes 0, 1, 2 and 3. The passes of an image tile
// come in order, so a count of passes says which they are.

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
#include <mutex>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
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

// A log that keeps no record still counts the batches, the passes its device
// rendered and the time it waited for its feed. A render node reports these
// for every device, whether or not the render keeps a trace of the batches.
// The case is 3 batches of 2 passes, and two waits of 20 ms.
TEST(BatchLogTest, CountsThePassesAndTheWaitsForTheFeedWithoutRecording) {
  constexpr std::chrono::milliseconds kWait{20};
  contract::pass::BatchLog unrecorded;
  for (std::uint32_t first = 0; first < 6; first += 2) {
    unrecorded.Record({.first = PassIndex(first),
                       .passes = PassCount(2),
                       .time = std::chrono::milliseconds(1)});
  }
  unrecorded.Waited(kWait);
  unrecorded.Waited(kWait);
  EXPECT_EQ(unrecorded.passes(), PassCount(6));
  EXPECT_EQ(unrecorded.batches().Value(), 3U);
  EXPECT_EQ(unrecorded.waited(), 2 * kWait);
  EXPECT_TRUE(unrecorded.records().empty());
}

// The device's clock counts a wait while it lasts, so the live progress sees
// it before it ends. A read 300 ms into a wait already counts those 300 ms.
// Once the wait ends, after 600 ms, the clock has counted it whole, and counts
// no more.
TEST(BatchLogTest, TheDevicesClockCountsTheWaitInProgress) {
  constexpr std::chrono::milliseconds kWait{600};
  contract::pass::BatchLog log;
  base::machine::WaitClock clock;
  log.CountWaitsIn(clock);
  const auto start = std::chrono::steady_clock::now();
  log.WaitBegan(start);
  EXPECT_EQ(clock.Total(start + std::chrono::milliseconds(300)),
            std::chrono::milliseconds(300));
  log.Waited(kWait);
  EXPECT_EQ(clock.Total(start + kWait), kWait);
  EXPECT_EQ(clock.Total(start + std::chrono::seconds(10)), kWait);
  EXPECT_EQ(log.waited(), kWait);
}

// A product renders at least one sample, as a pixel needs one to have a
// value. A product of 0 passes hands out its image tiles with 1.
TEST(ImageTileCounterTest, CountsOnePassAtLeast) {
  contract::pass::ImageTileCounter passes(SampleCount(0));

  EXPECT_EQ(passes.count(), PassCount(1));
  const contract::pass::TakenZone taken =
      passes.TryTakeZone({.first = base::quantity::ImageTileIndex(0),
                          .end = base::quantity::ImageTileIndex(1)},
                         {});
  EXPECT_EQ(taken.passes.first, PassIndex(0));
  EXPECT_EQ(taken.passes.end, PassIndex(1));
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

// `passes` passes of kZone.
contract::film::ZonePasses InZone(PassCount passes) { return {kZone, passes}; }

// TakeFilms of `films`, as passes of kZone: returns how many they are.
PassCount TakeInZone(std::span<contract::film::HostFilm> films,
                     const contract::film::FilmLayout& layout,
                     const contract::film::FilmBuffers& into) {
  const base::quantity::ImageTilePassTotal passes =
      contract::film::TakeFilms(films, layout, into);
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
      TwoPixels(), InZone(PassCount(passes)), [&](std::span<float> into) {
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

  const auto written =
      film.Write(TwoPixels(), InZone(PassCount(8)), [](std::span<float>) {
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

// Records `passes` passes of `zone`, just rendered into the device film of
// `hand_off`, as a device does after each step: tells the film schedule, and
// answers a copy request with `copy` when one waits.
template <typename Copier>
std::expected<void, base::core::Error> AfterStep(
    contract::film::FilmHandOff& hand_off, contract::product::Zone zone,
    PassCount passes, const Copier& copy) {
  hand_off.Add(contract::film::ZonePasses(zone, passes));
  hand_off.Schedule();
  return hand_off.IsAsked() ? hand_off.Answer(copy)
                            : std::expected<void, base::core::Error>();
}

// A hand-off's memory follows the zones its device film gains, step after
// step, not the passes asked for
// (docs/adr/0003-no-allocations-on-the-hot-path.md). A product may ask for
// any samples per pixel the protocol carries, far more passes than a machine
// could hold. Here the product asks for 2³² − 1 passes, and the device takes
// all of them in kZone. The host's film gets the passes the device rendered.
TEST(FilmHandOffTest, HoldsRoomForTheZonesItGainsNotThePassesAskedFor) {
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

  hand_off.Taking(InZone(PassCount(0xFFFFFFFFU)));
  for (int step = 0; step < 3; ++step) {
    ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(4), copy).has_value());
  }

  ASSERT_TRUE(hand_off.AtTheEnd(copy).has_value());

  contract::film::ZonePasses passes;
  host.Read([&](const contract::film::FilmView& view) {
    if (view.zones != nullptr) {
      passes = *view.zones;
    }
  });
  EXPECT_EQ(passes, InZone(PassCount(12)));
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
// step it was rendering. The case is a device on a render node, which takes
// 16 passes of kZone:
//
//   passes      what happens                      after the failure
//   [0, 4)      rendered                          the host has them
//   [4, 8)      rendered, then a hand-over        the host has them
//   [8, 10)     rendered                          lost, counted finished
//   [10, 16)    the device fails on them          lost, not finished
//
// The feed had counted [8, 10) as finished. So the loss says how many of its
// passes that is: 2.
TEST(FilmHandOffTest, LosesThePassesSinceItsLastHandOverAndTheStepItFailed) {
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

  hand_off.Taking(InZone(PassCount(16)));
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(4), CopyHalves).has_value());
  copies.Raise();
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(4), CopyHalves).has_value());
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(2), CopyHalves).has_value());

  const contract::film::LostPasses lost = hand_off.Lost();
  EXPECT_EQ(lost.passes, InZone(PassCount(8)));
  EXPECT_EQ(lost.finished, base::quantity::ImageTilePassTotal(2));
}

// A hand-over that fails loses the passes of the film it would have handed
// over, the step just rendered among them. The device takes passes [0, 6),
// renders [0, 4), then [4, 6), after which its hand-over fails. It loses
// [0, 6). Its feed counted all 6 as finished, as the device rendered them.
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

  hand_off.Taking(InZone(PassCount(6)));
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(4), CopyHalves).has_value());
  copies.Raise();
  ASSERT_FALSE(AfterStep(hand_off, kZone, PassCount(2), CopyFails).has_value());

  const contract::film::LostPasses lost = hand_off.Lost();
  EXPECT_EQ(lost.passes, InZone(PassCount(6)));
  EXPECT_EQ(lost.finished, base::quantity::ImageTilePassTotal(6));
}

// Off a render node, a device copies its film and keeps its passes. The
// passes of the copy the host holds are not lost. The device takes passes
// [0, 12), renders [0, 4), copies its film after [4, 8), then fails on
// [8, 12). It loses [8, 12) alone.
TEST(FilmHandOffTest, KeepsThePassesOfTheCopyTheHostHolds) {
  contract::product::CopyRequest copies;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.samples_per_pixel = SampleCount(16);
  frame.copies = &copies;
  contract::film::HostFilm host;
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);

  hand_off.Taking(InZone(PassCount(12)));
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(4), CopyHalves).has_value());
  copies.Raise();
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(4), CopyHalves).has_value());

  const contract::film::LostPasses lost = hand_off.Lost();
  EXPECT_EQ(lost.passes, InZone(PassCount(4)));
  EXPECT_EQ(lost.finished, base::quantity::ImageTilePassTotal(0));
}

// The sample of `pass` at `value`, one of a film's means. Samples differ
// from pass to pass, so a mean tells which passes it averages.
float SampleOf(std::uint32_t pass, std::size_t value) {
  return static_cast<float>((pass * 7U) % 13U) + static_cast<float>(value);
}

// The image tile of each pixel of TwoPixels, in the tests where devices
// render side by side: pixel 0 is image tile 0, and pixel 1 is image tile 1.
// A device renders the passes of one of them, as two devices never render one
// image tile at once.
contract::product::Zone TileOf(std::size_t pixel) {
  const base::quantity::ImageTileIndex first(static_cast<std::uint32_t>(pixel));
  return {.first = first, .end = first + base::quantity::ImageTileCount(1)};
}

// The means of `pixel` in a film of TwoPixels: its 2 channels.
constexpr std::size_t kPixelMeans = kMeans / kPixels;

// Renders the passes [first, first + passes) of `pixel` into `film`, a film
// of TwoPixels whose pixel holds `held` passes, as a device does. Each mean of
// the pixel becomes the running mean of SampleOf over its passes, and its
// count the passes it then holds.
void RenderStep(std::vector<float>& film, std::size_t pixel, PassCount held,
                std::uint32_t first, std::uint32_t passes) {
  const std::span<float> means =
      std::span(film).subspan(kPixels + (pixel * kPixelMeans), kPixelMeans);
  for (std::uint32_t pass = first; pass < first + passes; ++pass) {
    const contract::film::PassCounts counts{
        .before = base::quantity::SamplesIn(held + PassCount(pass - first)),
        .batch = SampleCount(1),
    };
    for (std::size_t channel = 0; channel < kPixelMeans; ++channel) {
      means[channel] = contract::film::UpdateMean(
          means[channel], SampleOf(pass, (pixel * kPixelMeans) + channel),
          counts);
    }
  }
  film.at(pixel) = static_cast<float>((held + PassCount(passes)).Value());
}

// The mean of SampleOf at `value` over the passes [first, end).
double MeanOf(std::uint32_t first, std::uint32_t end, std::size_t value) {
  double sum = 0.0;
  for (std::uint32_t pass = first; pass < end; ++pass) {
    sum += static_cast<double>(SampleOf(pass, value));
  }
  return sum / static_cast<double>(end - first);
}

// How a device gives its film: it copies it whole, or hands it over by swap
// and zero.
enum class Given : std::uint8_t { kCopied, kSwapped };

// Expects `film`, a film of TwoPixels, to hold the mean of SampleOf over the
// passes of each pixel's image tile that `passes` gives, and their count. A
// copied film holds the first passes of each image tile, [0, n). A film
// handed over by swap and zero holds the passes after those of the films
// before it, [first, first + n). Sets `first` past them.
void ExpectMeansOfTheirPasses(const contract::film::FilmBuffers& film,
                              const contract::film::ZonePasses& passes,
                              std::array<std::uint32_t, kPixels>& first,
                              Given given) {
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    const std::uint32_t taken = passes.In(TileOf(pixel)).Value();
    if (taken == 0) {
      continue;
    }
    const std::uint32_t start = given == Given::kSwapped ? first.at(pixel) : 0;
    EXPECT_EQ(film.counts[pixel], static_cast<float>(taken));
    for (std::size_t channel = 0; channel < kPixelMeans; ++channel) {
      const std::size_t value = (pixel * kPixelMeans) + channel;
      EXPECT_NEAR(film.vars.front().pixels[value],
                  MeanOf(start, start + taken, value), 1e-3);
    }
    first.at(pixel) = start + taken;
  }
}

// A device of the tests where devices render side by side: renders `passes`
// passes of the image tile of `pixel` into `host`, in steps of `size`, as
// `frame` says, and gives its film as a device does.
void RenderPixel(const contract::product::FrameParameters& frame,
                 contract::film::HostFilm& host, std::size_t pixel,
                 std::uint32_t passes, std::uint32_t size) {
  const contract::film::FilmLayout layout = TwoPixels();
  contract::film::FilmHandOff hand_off(frame, layout, host);
  std::vector<float> film(layout.floats.Value(), 0.0F);
  const auto copy = [&](std::span<float> into) {
    std::ranges::copy(film, into.begin());
    return std::expected<void, base::core::Error>();
  };
  const contract::product::Zone zone = TileOf(pixel);
  hand_off.Taking(contract::film::ZonePasses(zone, PassCount(passes)));
  for (std::uint32_t first = 0; first < passes; first += size) {
    const std::uint32_t step = std::min(size, passes - first);
    RenderStep(film, pixel, hand_off.held().In(zone), first, step);
    ASSERT_TRUE(AfterStep(hand_off, zone, PassCount(step), copy).has_value());
  }
  EXPECT_TRUE(hand_off.AtTheEnd(copy).has_value());
}

// The passes of a take, in each image tile, are exactly the passes its means
// average there. Two devices render an image tile each while the host raises
// copy requests and takes whatever copies the films hold. A device copies its
// whole film, so each take holds the first passes of each image tile it
// reaches, as many as its counts say, and the mean of SampleOf over them.
// Together the takes reach every pass.
TEST(TakeFilmsTest, GivesThePassesOfTheMeansItTakesWhileDevicesRender) {
  constexpr std::uint32_t kPasses = 4096;
  contract::product::CopyRequest copies;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.copies = &copies;
  std::array<contract::film::HostFilm, 2> films;
  const contract::film::FilmLayout layout = TwoPixels();
  // The most passes a take gave of each pixel.
  std::array<std::uint32_t, kPixels> reached{};
  // Checks the take of what the films hold now.
  const auto check = [&] {
    Buffers buffers(0.0F);
    contract::film::ZonePasses passes;
    const base::quantity::ImageTilePassTotal taken =
        contract::film::TakeFilms(films, layout, buffers.View(), &passes);
    ASSERT_EQ(contract::film::ImageTilePasses(passes), taken);
    std::array<std::uint32_t, kPixels> first{};
    ExpectMeansOfTheirPasses(buffers.View(), passes, first, Given::kCopied);
    for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
      reached.at(pixel) = std::max(reached.at(pixel), first.at(pixel));
    }
  };

  std::atomic<std::uint32_t> done{0};
  {
    const std::jthread first([&] {
      RenderPixel(frame, films.at(0), 0, kPasses, 3);
      ++done;
    });
    const std::jthread second([&] {
      RenderPixel(frame, films.at(1), 1, kPasses, 5);
      ++done;
    });
    while (done.load() < 2) {
      static_cast<void>(copies.Raise());
      check();
      std::this_thread::yield();
    }
  }

  check();
  EXPECT_EQ(reached, (std::array<std::uint32_t, kPixels>{kPasses, kPasses}));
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

// Partial films fold to the mean of every pass, weighted by their counts. Two
// devices of a render node render an image tile each. Each hands its device
// film over whole, and starts again at zero passes. The test asks for a partial
// film every 7 steps, where a render node asks at regular times. It takes the
// partial film once a device hands its device film over. The case checks that:
//
// - each partial film holds the mean of SampleOf over exactly its passes, the
//   ones after those of the partial films before it;
// - the coordinator node's fold of them all, in the order they come, holds
//   every pass once;
// - the fold holds the mean of SampleOf over every pass, up to the rounding
//   of the merges.
TEST(PartialFilmsTest, FoldToTheMeanOfEveryPassWeightedByTheirCounts) {
  constexpr std::uint32_t kPasses = 4096;
  contract::product::CopyRequest requests;
  contract::product::FrameParameters frame;
  frame.image.window = kWindow;
  frame.copies = &requests;
  std::array<contract::film::HostFilm, 2> films;
  const contract::film::FilmLayout layout = TwoPixels();
  std::vector<float> buffer(kMeans, 0.0F);
  const std::array vars = {ColorOf(buffer)};
  const contract::film::FilmImageTiles tiles(kWindow, frame.image_tile_order);
  contract::pass::PartialFilms partial(films, layout, tiles, vars, requests);
  // The product film, and the passes it holds, which the devices'
  // threads fold into, one at a time.
  std::mutex folding;
  Buffers folded(0.0F);
  std::array<std::uint32_t, kPixels> first{};
  base::quantity::ImageTilePassTotal folded_passes;
  std::uint64_t partial_films = 0;
  const contract::pass::FilmSink send =
      [&](const contract::film::FilmBuffers& film,
          const contract::film::ZonePasses& passes,
          const contract::film::FilmImageTiles& /*tiles*/) {
        const std::scoped_lock lock(folding);
        ++partial_films;
        ASSERT_EQ(film.vars.size(), 1U);
        ExpectMeansOfTheirPasses(film, passes, first, Given::kSwapped);
        // The film as it goes on the wire: its counts, then its one plane.
        std::vector<float> floats(film.counts.begin(), film.counts.end());
        floats.insert(floats.end(), film.vars.front().pixels.begin(),
                      film.vars.front().pixels.end());
        folded_passes += contract::film::MergeFilm(
            {.means = floats,
             .passes = contract::film::ImageTilePasses(passes)},
            folded_passes, layout, folded.View());
      };

  EveryFewBatches schedule(
      7, [&] { partial.Ask(); },
      [&] { static_cast<void>(partial.Take(send)); });
  frame.partial_films = &schedule;
  {
    const std::jthread one(
        [&] { RenderPixel(frame, films.at(0), 0, kPasses, 3); });
    const std::jthread two(
        [&] { RenderPixel(frame, films.at(1), 1, kPasses, 5); });
  }
  // What the devices handed over after the last take: the last film.
  static_cast<void>(partial.Take(send));

  EXPECT_GT(partial_films, 1U);
  EXPECT_EQ(folded_passes, base::quantity::ImageTilePassTotal(2 * kPasses));
  EXPECT_EQ(first, (std::array<std::uint32_t, kPixels>{kPasses, kPasses}));
  EXPECT_EQ(folded.counts,
            std::vector<float>(kPixels, static_cast<float>(kPasses)));
  for (std::size_t value = 0; value < kMeans; ++value) {
    EXPECT_NEAR(folded.color.at(value), MeanOf(0, kPasses, value), 1e-3);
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
  ASSERT_TRUE(film.Add(TwoPixels(), InZone(PassCount(1)), filled(1.0F, 4.0F))
                  .has_value());
  ASSERT_TRUE(film.Add(TwoPixels(), InZone(PassCount(3)), filled(3.0F, 0.0F))
                  .has_value());
  std::vector<float> means;
  PassCount passes;
  film.Take([&](const contract::film::FilmView& view) {
    means.assign(view.means.begin(), view.means.end());
    passes = view.zones->In(kZone);
  });
  base::quantity::ImageTilePassTotal left(1);
  film.Read([&](const contract::film::FilmView& view) { left = view.passes; });

  EXPECT_EQ(means, FilmOf({4.0F, 4.0F}, std::vector<float>(kMeans, 1.0F)));
  EXPECT_EQ(passes, PassCount(4));
  EXPECT_EQ(left, base::quantity::ImageTilePassTotal(0));
}

// A device copies its device film once per copy request, after the step that
// follows the request. A step with no new request copies nothing.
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

  hand_off.Taking(InZone(PassCount(6)));
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(2), copy).has_value());
  const int unasked = copied;
  copies.Raise();
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(2), copy).has_value());
  const int answered = copied;
  ASSERT_TRUE(AfterStep(hand_off, kZone, PassCount(2), copy).has_value());

  EXPECT_EQ(unasked, 0);
  EXPECT_EQ(answered, 1);
  EXPECT_EQ(copied, 1);
}

}  // namespace
}  // namespace umbra::device::pipeline
