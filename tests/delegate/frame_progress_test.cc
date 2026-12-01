// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of FrameProgress, what a checkpoint reads of the frame in progress,
// when several products render at once: a device that finds no pass left
// in a product moves to the next while the others finish it
// (docs/adr/0027-devices-run-one-frame-ahead.md). A checkpoint then holds
// every product rendering, each with exactly the passes its devices' films
// hold, and waits for no device that has not begun a product: that device
// may still be on the product before, and its film of this one holds
// nothing yet.

#include "frame_progress.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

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

// A product rendering on two devices: what its devices hand the host.
struct Rendering {
  Rendering() {
    layout.count = 1;
    layout.floats = 1;
    for (DeviceWatch& watch : watches) {
      watch.wait = DeviceWait::kAwaited;
    }
  }

  // Has the `index`th device hold the passes of `ranges`, whose mean is
  // `mean`, and return: it copies nothing more.
  void Returned(std::size_t index, const device::PassRanges& ranges,
                float mean) {
    ASSERT_TRUE(films.at(index)
                    .Write(1, ranges,
                           [mean](std::span<float> into) {
                             into.front() = mean;
                             return std::expected<void, core::Error>();
                           })
                    .has_value());
    watches.at(index).begun.store(true);
    watches.at(index).done.store(true);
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

TEST(FrameProgressTest, ACheckpointHoldsEveryProductRendering) {
  FrameProgress progress;
  const std::uint64_t frame1 =
      progress.BeginFrame(1.0, {OnePixel(8), OnePixel(8)});
  Rendering first;
  Rendering second;
  progress.BeginProduct(frame1, 0, first.View());
  progress.BeginProduct(frame1, 1, second.View());
  // The first device moved on to product 1; the second still renders
  // product 0, and has not begun product 1.
  first.Returned(0, {{.first = 0, .end = 4}}, 1.5F);
  first.Returned(1, {{.first = 4, .end = 6}}, 4.5F);
  second.Returned(0, {{.first = 0, .end = 2}}, 0.5F);

  const std::vector<CheckpointFrame> checkpoint =
      progress.Checkpoint(1.0, std::stop_token());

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
  FrameProgress progress;
  const std::uint64_t frame1 = progress.BeginFrame(1.0, {OnePixel(8)});
  Rendering rendering;
  progress.BeginProduct(frame1, 0, rendering.View());
  // The first device has returned. The second, awaited, has neither begun
  // nor copied anything for the request the checkpoint raises: were a
  // checkpoint to wait for it, it would wait until the device reached the
  // product, which here is never, and the test would time out.
  rendering.Returned(0, {{.first = 0, .end = 3}}, 1.0F);

  const std::vector<CheckpointFrame> checkpoint =
      progress.Checkpoint(1.0, std::stop_token());

  ASSERT_EQ(checkpoint.size(), 1U);
  EXPECT_EQ(checkpoint.front().products.at(0).ranges,
            (device::PassRanges{{.first = 0, .end = 3}}));
}

TEST(FrameProgressTest, AnEndedProductHoldsItsBuffersAndLeavesTheOthers) {
  FrameProgress progress;
  const std::uint64_t frame1 =
      progress.BeginFrame(1.0, {OnePixel(4), OnePixel(4)});
  Rendering first;
  Rendering second;
  progress.BeginProduct(frame1, 0, first.View());
  progress.BeginProduct(frame1, 1, second.View());
  second.Returned(0, {{.first = 0, .end = 1}}, 0.0F);
  const std::array<float, 1> buffer{1.5F};
  progress.EndProduct(frame1, 0, device::PassRanges{{.first = 0, .end = 4}},
                      {std::span<const float>(buffer)});

  const std::vector<CheckpointFrame> checkpoint =
      progress.Checkpoint(1.0, std::stop_token());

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
  FrameProgress progress;
  const std::uint64_t frame1 = progress.BeginFrame(1.0, {OnePixel(8)});
  const std::uint64_t frame2 = progress.BeginFrame(2.0, {OnePixel(8)});
  Rendering older;
  Rendering newer;
  progress.BeginProduct(frame1, 0, older.View());
  progress.BeginProduct(frame2, 0, newer.View());
  older.Returned(0, {{.first = 0, .end = 8}}, 3.5F);
  newer.Returned(1, {{.first = 0, .end = 2}}, 0.5F);

  const std::vector<CheckpointFrame> checkpoint =
      progress.Checkpoint(1.0, std::stop_token());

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
  FrameProgress progress;
  const std::uint64_t frame1 = progress.BeginFrame(1.0, {OnePixel(4)});
  const std::uint64_t frame2 = progress.BeginFrame(2.0, {OnePixel(4)});
  const std::array<float, 1> buffer{1.5F};
  progress.EndProduct(frame1, 0, device::PassRanges{{.first = 0, .end = 4}},
                      {std::span<const float>(buffer)});
  progress.EndProduct(frame2, 0, device::PassRanges{{.first = 0, .end = 4}},
                      {std::span<const float>(buffer)});

  progress.EndFrame();
  const std::vector<CheckpointFrame> second =
      progress.Checkpoint(2.0, std::stop_token());
  progress.EndFrame();
  const std::vector<CheckpointFrame> after =
      progress.Checkpoint(3.0, std::stop_token());

  ASSERT_EQ(second.size(), 1U);
  EXPECT_EQ(second.front().frame, 2.0);
  EXPECT_EQ(second.front().products.at(0).ranges.passes(), 4U);
  ASSERT_EQ(after.size(), 1U);
  EXPECT_EQ(after.front().frame, 3.0);
  EXPECT_EQ(after.front().products.at(0).ranges.passes(), 0U);
  EXPECT_TRUE(after.front().products.at(0).file.empty());
}

TEST(FrameProgressTest, NoCheckpointBeforeAnyFrame) {
  FrameProgress progress;

  EXPECT_TRUE(progress.Checkpoint(1.0, std::stop_token()).empty());
}

}  // namespace
}  // namespace umbra::delegate::internal
