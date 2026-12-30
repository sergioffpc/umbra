// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what `umbra stats` shows of the denoise of a scene's frames
// (apps/umbra/stats_denoise.h). The tests check that:
// - the section has a heading and one line per product, with its frames, how
//   many were not finished, their time summed and the kinds of device;
// - with --frame, the section has one line per entry of the frame, and the
//   entries of a frame are found by its name, the default time included;
// - there is no section without an entry;
// - the joined JSON keeps its members, and gains `denoise`, with the entries
//   as the file holds them.

#include "stats_denoise.h"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/denoise/denoise_plan.h"
#include "umbra/denoise/denoise_stats.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::quantity::TimeCode;
using ::umbra::contract::metric::DeviceKind;
using ::umbra::denoise::DenoisedFrame;
using ::umbra::denoise::FrameState;
using ::umbra::stats::DenoiseText;
using ::umbra::stats::FrameDenoiseText;
using ::umbra::stats::FrameEntries;
using ::umbra::stats::WithDenoise;

// The entry of frame `frame` of `product`, denoised in `seconds` on `device`.
// None is the frame of the default time.
DenoisedFrame EntryOf(std::string product, std::optional<double> frame,
                      double seconds = 2.5,
                      DeviceKind device = DeviceKind::kCpu,
                      FrameState state = FrameState::kFinished) {
  return {
      .product = std::move(product),
      .time_code =
          frame.transform([](double value) { return TimeCode(value); }),
      .device = device,
      .time = std::chrono::duration<double>(seconds),
      .state = state,
  };
}

// Each product has a line under the heading, which sums its frames.
TEST(StatsDenoiseTest, ShowsOneLinePerProduct) {
  const std::vector<DenoisedFrame> frames = {
      EntryOf("/Render/albedo", 1.0, 1.0, DeviceKind::kGpu),
      EntryOf("/Render/beauty", 1.0, 2.0),
      EntryOf("/Render/beauty", 2.0, 3.0, DeviceKind::kGpu,
              FrameState::kUnfinished),
      EntryOf("/Render/beauty", 3.0, 4.0),
  };

  EXPECT_EQ(DenoiseText(frames),
            "Denoise\n"
            "  /Render/albedo: 1 frame, all finished, 1.00 s, gpu\n"
            "  /Render/beauty: 3 frames, 1 not finished, 9.00 s, cpu and "
            "gpu\n");
}

// --frame shows the entries of that frame, found by its name.
TEST(StatsDenoiseTest, ShowsTheEntriesOfOneFrame) {
  const std::vector<DenoisedFrame> frames = {
      EntryOf("/Render/beauty", {}, 0.5),
      EntryOf("/Render/beauty", 12.5, 2.0, DeviceKind::kCpu,
              FrameState::kUnfinished),
      EntryOf("/Render/depth", 12.5, 1.0),
  };

  const std::vector<DenoisedFrame> chosen = FrameEntries(frames, "12.5");

  EXPECT_EQ(FrameDenoiseText(chosen),
            "Denoise\n"
            "  /Render/beauty: 2.00 s, cpu, not finished\n"
            "  /Render/depth: 1.00 s, cpu, finished\n");
  EXPECT_EQ(FrameEntries(frames, "default").size(), 1U);
  EXPECT_TRUE(FrameEntries(frames, "7").empty());
}

// Without an entry there is no section.
TEST(StatsDenoiseTest, ShowsNothingWithoutAnEntry) {
  EXPECT_EQ(DenoiseText({}), "");
  EXPECT_EQ(FrameDenoiseText({}), "");
}

// `denoise` follows the members of the joined object, and holds the entries.
TEST(StatsDenoiseTest, AddsTheEntriesAsDenoise) {
  const Value joined = Object{
      {.name = "frames", .value = Array()},
      {.name = "totals", .value = Object()},
  };
  const std::vector<DenoisedFrame> frames = {EntryOf("/Render/beauty", 1.0)};

  const Value report = WithDenoise(joined, frames);

  const auto* const members = std::get_if<Object>(&report.data());
  ASSERT_NE(members, nullptr);
  ASSERT_EQ(members->size(), 3U);
  EXPECT_EQ(members->at(0).name, "frames");
  EXPECT_EQ(members->at(1).name, "totals");
  EXPECT_EQ(members->at(2).name, "denoise");
  const auto* const entries = std::get_if<Array>(&members->at(2).value.data());
  ASSERT_NE(entries, nullptr);
  ASSERT_EQ(entries->size(), 1U);
  const Value* const product = Find(entries->front(), "product");
  ASSERT_NE(product, nullptr);
  EXPECT_EQ(std::get<std::string>(product->data()), "/Render/beauty");
}

}  // namespace
}  // namespace umbra::umbra
