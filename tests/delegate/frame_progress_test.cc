// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of FrameProgress, what a checkpoint reads of a frame in progress,
// and of the checkpoint taken from every frame in progress, when
// several products render at once: a device that finds no pass left in a
// product moves to the next while the others finish it
// (docs/adr/0027-devices-run-one-frame-ahead.md). A checkpoint then holds
// every product rendering, each with exactly the passes its devices' films
// hold, and waits for no device that has not begun a product: that device
// may still be on the product before, and its film of this one holds
// nothing yet. It waits for the others on a bell, woken as each answers
// its request or returns.

#include "frame_progress.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/film.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::delegate::internal {
namespace {

// A product of one pixel, one var of one channel, and `passes` passes.
ProgressProduct OnePixel(std::uint32_t passes) {
  return {
      .file = "image.exr",
      .resolution = {1, 1},
      .data_origin = {0, 0},
      .data_size = {1, 1},
      .samples_per_pixel = passes,
      .vars = {{.name = "color", .channels = 1}},
  };
}

// The progress of frame `frame`, of `products`, as a frame in progress
// shares it with a checkpoint.
std::shared_ptr<FrameProgress> FrameOf(double frame,
                                       std::vector<ProgressProduct> products) {
  return std::make_shared<FrameProgress>(frame, std::move(products));
}

// The checkpoint of `frames`, the oldest not written being `frame`, after
// a frame of `last`'s products has begun, with no file.
std::vector<CheckpointFrame> Taken(
    std::span<const std::shared_ptr<FrameProgress>> frames,
    const std::vector<ProgressProduct>& last, double frame) {
  AwaitCopies(frames, std::stop_token());
  return internal::CheckpointOf(frames, &last, {}, frame);
}

// A product rendering on two devices, of a frame whose progress is
// `progress`: what its devices hand the host.
struct Rendering {
  explicit Rendering(FrameProgress& progress) : copies(&progress.answers()) {
    layout.count = 1;
    layout.floats = 1;
    for (DeviceWatch& watch : watches) {
      watch.wait = DeviceWait::kAwaited;
    }
  }

  // Has the `index`th device, begun, copy its film holding the passes of
  // `ranges`, whose mean is `mean`, as the answer to request `request`.
  void Copied(std::size_t index, const device::PassRanges& ranges, float mean,
              std::uint64_t request) {
    watches.at(index).begun.store(true);
    ASSERT_TRUE(films.at(index)
                    .Write(
                        1, ranges,
                        [mean](std::span<float> into) {
                          into.front() = mean;
                          return std::expected<void, core::Error>();
                        },
                        request)
                    .has_value());
    copies.Answered();
  }

  // Has the `index`th device hold the passes of `ranges`, whose mean is
  // `mean`, and return: it copies nothing more.
  void Returned(std::size_t index, const device::PassRanges& ranges,
                float mean) {
    Copied(index, ranges, mean, 0);
    watches.at(index).done.store(true);
    copies.Answered();
  }

  // What FrameProgress::BeginProduct reads.
  [[nodiscard]] RenderingProduct View() {
    return {
        .films = films,
        .layout = &layout,
        .copies = &copies,
        .devices = watches,
    };
  }

  std::array<device::HostFilm, 2> films;
  std::array<DeviceWatch, 2> watches;
  device::FilmLayout layout;
  device::CopyRequest copies;
};

// Whether `holds` came to hold within a few seconds, which a wait that
// misses its wake never does.
bool InTime(const std::function<bool()>& holds) {
  constexpr std::chrono::seconds kPatience{10};
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (!holds() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return holds();
}

TEST(FrameProgressTest, ACheckpointHoldsEveryProductRendering) {
  const std::vector<ProgressProduct> products{OnePixel(8), OnePixel(8)};
  const std::array frames{FrameOf(1.0, products)};
  FrameProgress& progress = *frames.front();
  Rendering first(progress);
  Rendering second(progress);
  progress.BeginProduct(0, first.View());
  progress.BeginProduct(1, second.View());
  // The first device moved on to product 1; the second still renders
  // product 0, and has not begun product 1.
  first.Returned(0, {{.first = 0, .end = 4}}, 1.5F);
  first.Returned(1, {{.first = 4, .end = 6}}, 4.5F);
  second.Returned(0, {{.first = 0, .end = 2}}, 0.5F);

  const std::vector<CheckpointFrame> checkpoint = Taken(frames, products, 1.0);

  ASSERT_EQ(checkpoint.size(), 1U);
  const CheckpointFrame& frame = checkpoint.front();
  ASSERT_EQ(frame.products.size(), 2U);
  const CheckpointProduct& product0 = frame.products.at(0);
  EXPECT_EQ(product0.ranges, (device::PassRanges{{.first = 0, .end = 6}}));
  // (4 · 1.5 + 2 · 4.5) / 6: the mean of passes 0 to 5.
  EXPECT_FLOAT_EQ(product0.vars.at(0).means.at(0), 2.5F);
  const CheckpointProduct& product1 = frame.products.at(1);
  EXPECT_EQ(product1.ranges, (device::PassRanges{{.first = 0, .end = 2}}));
  EXPECT_FLOAT_EQ(product1.vars.at(0).means.at(0), 0.5F);
}

TEST(FrameProgressTest, ACheckpointWaitsForNoDeviceThatHasNotBegun) {
  const std::vector<ProgressProduct> products{OnePixel(8)};
  const std::array frames{FrameOf(1.0, products)};
  Rendering rendering(*frames.front());
  frames.front()->BeginProduct(0, rendering.View());
  // The first device has returned. The second, awaited, has neither begun
  // nor copied anything for the request the checkpoint raises: were a
  // checkpoint to wait for it, it would wait until the device reached the
  // product, which here is never, and the test would time out.
  rendering.Returned(0, {{.first = 0, .end = 3}}, 1.0F);

  const std::vector<CheckpointFrame> checkpoint = Taken(frames, products, 1.0);

  ASSERT_EQ(checkpoint.size(), 1U);
  EXPECT_EQ(checkpoint.front().products.at(0).ranges,
            (device::PassRanges{{.first = 0, .end = 3}}));
}

// A checkpoint taken while both devices render waits for their answers on
// the frame's bell: it wakes as the first copies its film for the request,
// and as the second returns without a copy, and holds both films' passes.
TEST(FrameProgressTest, ACheckpointWakesAsEachDeviceAnswers) {
  const std::vector<ProgressProduct> products{OnePixel(8)};
  const std::array frames{FrameOf(1.0, products)};
  Rendering rendering(*frames.front());
  frames.front()->BeginProduct(0, rendering.View());
  for (DeviceWatch& watch : rendering.watches) {
    watch.begun.store(true);
  }
  std::atomic<bool> taken{false};
  std::vector<CheckpointFrame> checkpoint;
  {
    // Stopped, and so woken, as it is destroyed, should a wake be missed.
    const std::jthread checkpoints([&](const std::stop_token& stop) {
      AwaitCopies(frames, stop);
      checkpoint = CheckpointOf(frames, &products, {}, 1.0);
      taken.store(true);
    });
    ASSERT_TRUE(InTime([&] { return rendering.copies.generation() > 0; }));

    rendering.Copied(0, {{.first = 0, .end = 3}}, 1.0F,
                     rendering.copies.generation());
    rendering.Returned(1, {{.first = 3, .end = 5}}, 3.5F);

    EXPECT_TRUE(InTime([&] { return taken.load(); }));
  }

  ASSERT_EQ(checkpoint.size(), 1U);
  EXPECT_EQ(checkpoint.front().products.at(0).ranges,
            (device::PassRanges{{.first = 0, .end = 5}}));
  // (3 · 1 + 2 · 3.5) / 5: the mean of passes 0 to 4.
  EXPECT_FLOAT_EQ(checkpoint.front().products.at(0).vars.at(0).means.at(0),
                  2.0F);
}

TEST(FrameProgressTest, AnEndedProductHoldsItsBuffersAndLeavesTheOthers) {
  const std::vector<ProgressProduct> products{OnePixel(4), OnePixel(4)};
  const std::array frames{FrameOf(1.0, products)};
  FrameProgress& progress = *frames.front();
  Rendering first(progress);
  Rendering second(progress);
  progress.BeginProduct(0, first.View());
  progress.BeginProduct(1, second.View());
  second.Returned(0, {{.first = 0, .end = 1}}, 0.0F);
  const std::array<float, 1> buffer{1.5F};
  progress.EndProduct(0, device::PassRanges{{.first = 0, .end = 4}},
                      {std::span<const float>(buffer)});

  const std::vector<CheckpointFrame> checkpoint = Taken(frames, products, 1.0);

  ASSERT_EQ(checkpoint.size(), 1U);
  const CheckpointFrame& frame = checkpoint.front();
  EXPECT_EQ(frame.products.at(0).ranges,
            (device::PassRanges{{.first = 0, .end = 4}}));
  EXPECT_FLOAT_EQ(frame.products.at(0).vars.at(0).means.at(0), 1.5F);
  EXPECT_EQ(frame.products.at(1).ranges,
            (device::PassRanges{{.first = 0, .end = 1}}));
}

// One device has moved on to frame 2 while the other finishes frame 1: the
// checkpoint holds both frames, the oldest first.
TEST(FrameProgressTest, ACheckpointHoldsBothFramesInProgress) {
  const std::vector<ProgressProduct> products{OnePixel(8)};
  const std::array frames{FrameOf(1.0, products), FrameOf(2.0, products)};
  Rendering older(*frames.at(0));
  Rendering newer(*frames.at(1));
  frames.at(0)->BeginProduct(0, older.View());
  frames.at(1)->BeginProduct(0, newer.View());
  older.Returned(0, {{.first = 0, .end = 8}}, 3.5F);
  newer.Returned(1, {{.first = 0, .end = 2}}, 0.5F);

  const std::vector<CheckpointFrame> checkpoint = Taken(frames, products, 1.0);

  ASSERT_EQ(checkpoint.size(), 2U);
  EXPECT_EQ(checkpoint.at(0).frame, 1.0);
  EXPECT_EQ(checkpoint.at(0).products.at(0).ranges,
            (device::PassRanges{{.first = 0, .end = 8}}));
  EXPECT_EQ(checkpoint.at(1).frame, 2.0);
  EXPECT_EQ(checkpoint.at(1).products.at(0).ranges,
            (device::PassRanges{{.first = 0, .end = 2}}));
  EXPECT_FLOAT_EQ(checkpoint.at(1).products.at(0).vars.at(0).means.at(0), 0.5F);
}

// Once frame 1 is written, the checkpoint holds frame 2 alone; once frame 2
// is too, the frame named, which has not started, with no pass.
TEST(FrameProgressTest, AWrittenFrameLeavesTheCheckpoint) {
  const std::vector<ProgressProduct> products{OnePixel(4)};
  const std::array frames{FrameOf(1.0, products), FrameOf(2.0, products)};
  const std::array<float, 1> buffer{1.5F};
  for (const std::shared_ptr<FrameProgress>& frame : frames) {
    frame->EndProduct(0, device::PassRanges{{.first = 0, .end = 4}},
                      {std::span<const float>(buffer)});
  }

  frames.at(0)->End();
  const std::vector<CheckpointFrame> second = Taken(frames, products, 2.0);
  frames.at(1)->End();
  const std::vector<CheckpointFrame> after = Taken(frames, products, 3.0);

  ASSERT_EQ(second.size(), 1U);
  EXPECT_EQ(second.front().frame, 2.0);
  EXPECT_EQ(second.front().products.at(0).ranges.passes(), 4U);
  ASSERT_EQ(after.size(), 1U);
  EXPECT_EQ(after.front().frame, 3.0);
  EXPECT_EQ(after.front().products.at(0).ranges.passes(), 0U);
  EXPECT_TRUE(after.front().products.at(0).file.empty());
}

TEST(FrameProgressTest, NoCheckpointBeforeAnyFrame) {
  EXPECT_TRUE(internal::CheckpointOf({}, nullptr, {}, 1.0).empty());
}

}  // namespace
}  // namespace umbra::delegate::internal
